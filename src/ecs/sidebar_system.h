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
#include <thread>
#include <tuple>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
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
#include "search_hooks.h"
#include "view_editor.h"
#include "../search/suggestions.h"
#include "../ui/settings_catalog.h"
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
#include "settings_pane_list.h"
#include "layout_system.h"  // expanded_sidebar_width
#include "numeric_text.h"
#include "scroll_keep.h"
#include "../build_stamp.h"  // display_version
#include "../ui/transcript_copy.h"
#include "../ui/share.h"
#include "../ui/read_cursor.h"
#include "../keys.h"
#include "../util/latency.h"
#include "text_edit_actions.h"
#include "shell_chrome.h"
#include "bug_report_open.h"
#include "snooze_wake.h"
#include "catalog_board_data.h"
#include "../ui/field_caret.h"
#include "../ui/field_chrome.h"
#include "ui_imports.h"

namespace ecs {

struct SidebarSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>& ctx, float dt) override {
        hanabi::prof::Scope _sys("system.sidebar");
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

        drive_search_index(*app);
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
        // The width decides, not the target: see
        // LayoutSystem::sidebar_shows_rail. A fold keeps the full column
        // until it reaches the width that column was built for, and an
        // unfold keeps the rail until the same point.
        bool folded = LayoutSystem::sidebar_shows_rail(r.width);
        // The window bed, under everything. This system runs first, so it
        // owns the one drawing every card stands on.
        shell::thread_id() = app->pane().selectedId;
        div(ctx, mk(uiRoot, 999),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(hanabi::viewport::width()),
                                         pixels(hanabi::viewport::height())})
                .with_absolute_position()
                .with_translate(0.0f, 0.0f)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(0)
                .with_on_draw_bg([](RectangleType rect) { shell::draw_bed(rect); })
                .with_debug_name("window_bed"));
        if (!layout->sidebarShown) {
            render_row_menu(ctx, uiRoot, *app);
            return;
        }
        // The sidebar card: its shadow, its own un-veiled chrome field,
        // then the filed tab ground at the derived opacity over that
        // field (solid with no backdrop). Repainting the field matters,
        // because the bed under it wears the 30% veil and the sidebar in
        // the reference doesn't -- the collapsed rail comes through this
        // same card, so it gets the same rule.
        {
            const RectangleType card{r.x, r.y, r.width, r.height};
            const double ground = shell::backdrop_on() ? theme::grounds().sidebar : 1.0;
            div(ctx, mk(uiRoot, 998),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(r.width), pixels(r.height)})
                    .with_absolute_position()
                    .with_translate(r.x, r.y)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(0)
                    .with_on_draw_bg([card, ground,
                                      palette = shell::chrome_palette(),
                                      chromeTab = theme::chrome_tokens().sidebar_bg](
                                         RectangleType) {
                        shell::draw_shadow(card, theme::radius::kWindowFrame,
                                           theme::shadow::kWindowCard);
                        if (shell::backdrop_on()) shell::draw_field(card, palette);
                        theme::Color fill = chromeTab;
                        fill.a = static_cast<unsigned char>(std::lround(ground * 255.0));
                        shell::draw_rounded(card, theme::radius::kWindowFrame, fill);
                    })
                    .with_debug_name("sidebar_card"));
            div(ctx, mk(uiRoot, 997),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(r.width), pixels(r.height)})
                    .with_absolute_position()
                    .with_translate(r.x, r.y)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(7)
                    .with_on_draw_fg([card](RectangleType) {
                        shell::cut_corners(card, theme::radius::kWindowFrame);
                    })
                    .with_debug_name("sidebar_corners"));
            if (hanabi::ui_clock::headless_run())
                div(ctx, mk(uiRoot, 996),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(84), pixels(48)})
                        .with_absolute_position()
                        .with_translate(0.0f, 0.0f)
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_render_layer(8)
                        .with_on_draw_fg([](RectangleType) {
                            shell::draw_traffic_lights();
                        })
                        .with_debug_name("traffic_lights"));
        }

        auto panel = div(ctx, mk(uiRoot, 1000),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(r.width), pixels(r.height)})
                .with_absolute_position()
                .with_translate(r.x, r.y)
                .with_transparent_bg()
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_roundness(0.0f)
                .with_render_layer(app->showSettings && hosts_settings(r.width)
                                       ? 12
                                       : 1)
                .with_debug_name("sidebar"));

        render_header(ctx, panel.ent(), *layout, *app, folded);
        if (!folded) render_resize_handle(ctx, uiRoot, *layout, *app);
        // Children by parent, rebuilt only when the sub-agent catalog's
        // revision moves -- no pass over the main catalog is added.
        childIndex_.sync(app->subagentSessions, app->subagentCatalogRevision);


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

        // The reference's column order: brand, search, panels, Multiplexes,
        // Saved views and Filter, then the list the lit panel carves.
        const bool viewsOpen = true;
        rebuild_parent_index(*app);

        // Settings swaps the LOWER HALF of the column and nothing above it.
        // This used to replace the whole sidebar, which took the way out
        // with it: with Settings up there was no Home to click and no view
        // to switch to. The reference is explicit -- "Settings swaps the
        // LOWER half only... the shelf stays put, because it is how you get
        // back" (SidebarColumn) -- and its own capture shows the shelf live
        // beside an open Settings tab, with Settings marked as the current
        // view.
        if (app->showSettings && hosts_settings(r.width)) {
            columnTop_ = measure_column(*app, true);
            render_settings_search(ctx, panel.ent(), *app, r.width);
            render_smart_views(ctx, panel.ent(), *app, folded, r.width);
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
        columnTop_ = measure_column(*app, false);
        if (app->bulk.selecting) render_bulk_bar(ctx, panel.ent(), *app, r.width);
        else render_search(ctx, panel.ent(), *app, r.width);
        // Any non-empty query hides the panels outright: filtering the
        // shelf by name lost to hiding it, and the results get the room.
        if (app->searchQuery.find_first_not_of(" \t") == std::string::npos) {
            render_smart_views(ctx, panel.ent(), *app, folded, r.width);
            render_multiplexes(ctx, panel.ent(), *app, r.width);
        }
        render_saved_views_row(ctx, panel.ent(), *app, r.width);
        render_catalog_failure(ctx, panel.ent(), *app, r.width);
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
                .with_transparent_bg()
                .with_debug_name("sidebar_scroll"));
        // Each list keeps its own place in the shared entity, restored
        // before the window below reads the offset.
        keep_scroll_place(scroll.ent(), listScroll_, list_scroll_key(*app));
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
        const std::string q = app->searchQuery;
        int shown = 0;
        rowsRendered_ = 0;
        rowsMatched_ = 0;
        rowsFirst_ = 0;
        listContentY_ = 0.0f;
        listRowIndex_ = 0;
        auditFirstSet_ = false;
        if (app->subagentSidebarOpen) {
            shown += render_subagent_sidebar(ctx, scroll.ent(), *app, q, r.width);
        } else {
            const hanabi::views::SavedView* userView =
                app->savedViewId.empty()
                    ? nullptr
                    : Settings::get().saved_views().find(app->savedViewId);
            if (userView != nullptr && userView->builtIn) userView = nullptr;
            model::SidebarBuckets::KeepFn keep;
            if (userView != nullptr) {
                hanabi::views::SavedView effective = *userView;
                if (!effective.alsoFiltersSidebar) {
                    effective.scope = hanabi::views::Scope::Catalog;
                    effective.attention = hanabi::views::Attention::Any;
                }
                keep = [effective](const api::SessionSummary& s,
                                   const hanabi::sidebar_query::Query::Facts& f) {
                    return hanabi::views::keeps(
                        effective, s, f,
                        static_cast<std::int64_t>(std::time(nullptr)));
                };
            }
            std::string keepKey;
            if (userView != nullptr) {
                keepKey += userView->id;
                keepKey += '\x1f';
                keepKey += hanabi::views::scope_name(userView->scope);
                keepKey += '\x1f';
                keepKey += hanabi::views::attention_name(userView->attention);
                keepKey += '\x1f';
                keepKey += userView->workspace;
                keepKey += '\x1f';
                keepKey += userView->query;
                keepKey += userView->grouping.value_or("");
                keepKey += userView->sort.value_or("");
                keepKey += std::to_string(userView->schema);
            }
            model::ListOptions options;
            options.shelf = userView != nullptr ? "custom" : app->sidebarPanel;
            options.grouping = model::grouping_from(
                app->sidebarGroupingOverride.empty()
                    ? Settings::get().get_session_grouping()
                    : app->sidebarGroupingOverride);
            options.onlyUngrouped = Settings::get().get_only_ungrouped() &&
                                    model::grouping_has_ungrouped(options.grouping);
            options.visibility = visibility_rules(*app);
            options.sortOrder = Settings::get().get_sort_order();
            options.needsYouFirst = Settings::get().get_needs_you_first();
            options.snoozed = parked_snoozes(*app);
            for (const auto& sp : app->spaces) options.spaceKeys.push_back("space:" + sp.id);
            for (const auto& f : app->webFolders.folders)
                options.folderKeys.push_back("folder:" + f.id);
            if (userView != nullptr) {
                if (userView->grouping)
                    options.grouping = model::grouping_from(*userView->grouping);
                if (userView->sort) options.sortOrder = *userView->sort;
                if (userView->needsYouFirst)
                    options.needsYouFirst = *userView->needsYouFirst;
                if (userView->showOnlyUngrouped)
                    options.onlyUngrouped = *userView->showOnlyUngrouped &&
                        model::grouping_has_ungrouped(options.grouping);
                // "Also filter sidebar" off: the same query and arrangement
                // stand on Home, without touching the stored record.
                if (!userView->alsoFiltersSidebar) options.shelf = "custom";
            }
            options.searchContent = Settings::get().get_search_content();
            options.includeSubagents =
                Settings::get().get_search_include_subagents();
            options.includeArchived =
                Settings::get().get_search_include_archived();
            buckets_.rebuild(app->sessionCatalogRevision, app->sessions, q,
                             options, search_hooks(*app), keep, keepKey,
                             &app->subagentSessions);
            // The keyboard order is what is drawn, sections unfolded and
            // all: a visible row cannot be missing from it.
            app->searchDrawnIds.clear();
            if (!q.empty()) {
                std::unordered_set<std::string_view> seen;
                seen.reserve(buckets_.total_rows());
                for (const auto& section : buckets_.sections())
                    for (const auto* row : section.members)
                        if (seen.insert(row->id).second)
                            app->searchDrawnIds.push_back(row->id);
            }
            if (!q.empty()) render_search_notes(ctx, scroll.ent(), *app, r.width);
            app->automationCount = buckets_.automation_count();
            if (options.shelf == "pinned")
                if (const auto note = app->pinSync.note()) {
                    div(ctx, mk(scroll.ent(), 899),
                        ComponentConfig{}
                            .with_label(*note)
                            .with_size(ComponentSize{pixels(r.width - 16.0f), pixels(36)})
                            .with_margin(Margin{.left = pixels(8)})
                            .with_transparent_bg()
                            .with_custom_text_color(theme::text_secondary())
                            .with_font_size(theme::type::CHROME_BODY)
                            .with_alignment(TextAlignment::Left)
                            .with_debug_name("sb_pin_sync_note"));
                    listContentY_ += 36.0f;
                }
            render_view_sections(ctx, scroll.ent(), *app, r.width);
            hanabi::prof::Scope _plist("sidebar.list");
            bool firstSection = true;
            for (const auto& section : buckets_.sections()) {
                if (!firstSection) {
                    spacer(ctx, scroll.ent(), folder_base(section.key) + 196, 4.0f);
                    listContentY_ += 4.0f;
                }
                firstSection = false;
                const std::string name = section.title.empty()
                                             ? section_display_name(*app, section.key)
                                             : section.title;
                shown += render_folder(ctx, scroll.ent(), folder_base(section.key), name,
                                       section.key, section.members, *app, q, r.width,
                                       section.archived, true, section.headerless,
                                       section.page > 0 ? section.page : kBucketCap,
                                       &section);
            }
            // Before the first catalog answer there's a spinner with no
            // visible words, not an empty list pretending to be an answer.
            if (!app->liveListSeen && app->listError.empty() && shown == 0) {
                auto spin = div(ctx, mk(scroll.ent(), 901),
                    ComponentConfig{}
                        .with_label(" ")
                        .with_size(ComponentSize{pixels(24), pixels(24)})
                        .with_margin(Margin{.left = pixels(8), .top = pixels(12)})
                        .with_transparent_bg()
                        .with_on_draw_fg([](RectangleType rc) {
                            hanabi::status_glyph::draw_spinner(
                                rc.x + rc.width * 0.5f,
                                rc.y + rc.height * 0.5f, 7.0f,
                                theme::text_secondary(),
                                theme::chrome::sidebar(),
                                capture_clock::anim_time(
                                    afterhours::graphics::get_time()),
                                hanabi::status_mark::mm3_motion().reduceMotion);
                        })
                        .with_debug_name("sb_loading"));
                hanabi::a11y::set_name(spin.ent(), "Loading conversations\xe2\x80\xa6");
            }
        }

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

        if (!q.empty() && !app->subagentSidebarOpen)
            shown += render_settings_matches(ctx, scroll.ent(), *app, r.width);

        // No-results, in the reference's words, and never while the index
        // is still reading or the catalog has not answered: pending keeps
        // its counsel rather than flashing an empty state.
        if (!q.empty() && shown == 0 && !app->subagentSidebarOpen &&
            app->liveListSeen) {
            const bool partial = app->searchIndex.reading() &&
                                 Settings::get().get_search_content();
            const std::string copy =
                partial ? "Nothing matches \xe2\x80\x9c" + app->searchQuery +
                              "\xe2\x80\x9d in what has been read so far"
                        : "No sessions match \xe2\x80\x9c" + app->searchQuery + "\xe2\x80\x9d";
            div(ctx, mk(scroll.ent(), 900),
                ComponentConfig{}
                    .with_label(copy)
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
        render_search_suggestions(ctx, uiRoot, *app, r);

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
       {
           const std::string reading =
               "active " + std::to_string(active) + "  \xc2\xb7  completed " +
               std::to_string(completed) + "  \xc2\xb7  failed " +
               std::to_string(failed) + "  \xc2\xb7  blocked " +
               std::to_string(blocked);
           const float countsW =
               std::max(40.0f, panelW - kSbInset - kCountRightPad);
           auto counts = div(ctx, mk(head.ent(), 2),
                             count_row(countsW, 18.0f)
                                 .with_debug_name("subagents_counts"));
           hanabi::a11y::set_name(counts.ent(), reading, hanabi::a11y::Role::None);
           numeric_text::render(ctx, counts.ent(), reading, 18.0f,
                                theme::text_secondary(),
                                theme::type::CHROME_BODY_PT, false,
                                afterhours::colors::FontWeight::Regular,
                                std::max(1.0f, countsW - kAhTextInset));
       }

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
                   .with_transparent_bg()
                   .with_custom_hover_bg(
                       theme::row_hover_wash())
                   .with_click_activation(ClickActivationMode::Press)
                   .with_roundness(0.0f)
                   .with_debug_name("subagent_row_" + child.id));
           // The slot stays when status marks are off, as it does on a
           // thread row: the titles in this list line up on it.
           div(ctx, mk(row.ent(), 1),
               ComponentConfig{}
                   .with_label(" ")
                   .with_size(ComponentSize{pixels(16), pixels(24)})
                   .with_transparent_bg()
                   .with_on_draw_fg(
                       [glyph = sidebar_glyph(child),
                        show = row_mark_choices().status,
                        failed = child.tag == api::ThreadTag::Failed,
                        moment = row_moment(child, sidebar_glyph(child),
                                            child.tag == api::ThreadTag::Failed)](RectangleType rect) {
                           if (show)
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
                .with_padding(Padding{.top = pixels(0),
                                      .right = pixels(kRailIconInset),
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
                // No badge pad: this row holds one 28pt icon slot in a
                // 28pt row, and the shelf row's 8pt badge reserve made
                // that slot overflow its own row on every fold.
                .with_padding(Padding{.top = pixels(kSvPadTop), .right = pixels(0),
                                      .bottom = pixels(4.0f), .left = pixels(0)})
                .with_margin(Margin{.top = pixels(kSvFillTop), .right = pixels(0),
                                    .bottom = pixels(1.0f), .left = pixels(0)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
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
        if (railRevision_ != app.sessionCatalogRevision ||
            railShowAuto_ != app.showAutomation) {
            railSessions_.clear();
            rebuild_parent_index(app);
            const auto snoozed = parked_snoozes(app);
            const auto rules = visibility_rules(app);
            for (const api::SessionSummary& s : app.sessions)
                if (rail::shows(s, rules, snoozed)) railSessions_.push_back(s.id);
            railRevision_ = app.sessionCatalogRevision;
            railShowAuto_ = app.showAutomation;
        }
        const std::size_t n = railSessions_.size();

        // The column runs from under the rule to the rail's foot, priced
        // from the fixed heights above it rather than an expanding box,
        // which would grow with the dots it holds. It used to read last
        // frame's rect instead, and last frame is exactly what's wrong
        // during a fold: the first rail frame had no top at all, so the
        // arrow slots overflowed a column of height zero, and the next
        // frame's top still belonged to the card's old position.
        // Header, shelf, the search row (30 and its margin), then the rule
        // and its margin.
        const float above = kSbTitlebarH + kSbViewsTopPad +
                            static_cast<float>(panel_count(app)) * kSbViewRowH +
                            31.0f + 5.0f;
        const float colH = std::max(0.0f, r.height - above);
        if (colH < 2.0f * rail::kArrowSlotH) return;
        auto col = div(ctx, mk(parent, 63),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(colH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("rail_dots_col"));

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
        // The face's own line for 12pt, from the measured table. The old
        // multipliers ran on the converted pixel height, so they added a
        // second conversion on top of the first one: 21 and 22 points
        // between lines the reference pitches at 15, and a card a third
        // taller than its words. The sizes themselves are unstated in the
        // sheet, so only the pitch moves.
        const float titleLineH =
            theme::type_scale::measured_line_height(
                theme::type_scale::MeasuredFace::Chrome,
                theme::type::CHROME_BODY_PT)
                .value_or(std::round(titlePx));
        const float msgLineH = titleLineH;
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
        if (railPeekEpoch_ != api::disk_cache::epoch()) {
            railPeekEpoch_ = api::disk_cache::epoch();
            railPeekId_.clear();
            railPeekText_.clear();
            if (railPeekFuture_.valid())
                std::thread([f = std::move(railPeekFuture_)]() mutable {
                    (void)f;
                }).detach();
        }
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
        if (app.rowMenuViewId == kSavedMenuId) {
            render_saved_menu(ctx, uiRoot, app);
            return;
        }
        if (app.rowMenuViewId == kManageMenuId) {
            render_manage_menu(ctx, uiRoot, app);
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
            Companion,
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
        // The Companion's roster lives here rather than as a fifth header
        // glyph. It needs the conversation open, because the roster reads
        // what that conversation produced.
        add("Companion", "row_menu_companion", Action::Companion, "companion",
            !alreadyOpen);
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
            // The one-shot finish watch, in the direction it would move, so a
            // pick made under an old snapshot is refused rather than inverted.
            leaf(Settings::get().finish_watch(target->id)
                     ? "Don't notify me when finished"
                     : "Notify me when finished",
                 "row_menu_finish_watch",
                 Settings::get().finish_watch(target->id) ? "finish_watch_off"
                                                          : "finish_watch_on",
                 false);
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
            for (const auto& preset : hanabi::theme_presets::kPresets) {
                const bool current =
                    now.palette == preset.key ||
                    (now.palette.empty() && now.mode == preset.key);
                leaf(preset.label, std::string("row_menu_theme_") + preset.key,
                     preset.key, current);
            }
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
                case Action::Companion:
                    app.companionRosterOpen = true;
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
                    if (pickedAction == "finish_watch_on" ||
                        pickedAction == "finish_watch_off") {
                        Settings::get().set_finish_watch(
                            targetId, pickedAction == "finish_watch_on");
                    } else if (pickedAction == "mute" || pickedAction == "unmute") {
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
    static constexpr const char* kSavedMenuId = "\x1f" "saved";
    static constexpr const char* kManageMenuId = "\x1f" "manage";

    // One menu, native where the platform offers it and drawn where it
    // doesn't, returning the picked action id. Dismissal closes it here so
    // callers only act on a pick.
    std::optional<std::string> run_simple_menu(
        UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app,
        const std::string& scope, const char* dbg, const char* title,
        const std::vector<hanabi::surface::MenuItem>& items, int base = 8895) {
        hanabi::surface::MenuMetrics metrics;
        metrics.width = 260.0f;
        hanabi::surface::MenuResult result;
        std::string picked;
        if (!app.rowMenuNativeTried) {
            app.rowMenuNativeTried = true;
            app.rowMenuFocusBefore = static_cast<long long>(ctx.focus_id);
            hanabi::surface::native_menu_open(app.nativeRowMenu, scope, dbg, items,
                                              app.rowMenuX, app.rowMenuY,
                                              static_cast<long long>(ctx.focus_id));
        }
        if (app.nativeRowMenu.open()) {
            (void)menu_keys_for(app);
            result = hanabi::surface::native_menu_frame(ctx, uiRoot, base, dbg,
                                                        app.nativeRowMenu, scope);
            if (result.activated != hanabi::surface::kNoMenuRow)
                picked = app.nativeRowMenu.action_of(result.activated, result.activated_child);
        } else {
            result = hanabi::surface::context_menu(
                ctx, uiRoot, base, metrics, app.rowMenuX, app.rowMenuY, title, dbg,
                items, app.menuCursor, menu_keys_for(app),
                hanabi::surface::kContextMenuLayer, std::string_view());
            if (result.activated != hanabi::surface::kNoMenuRow)
                picked = result.activated_action.empty()
                             ? items[result.activated].action_id
                             : result.activated_action;
        }
        if (result.activated == hanabi::surface::kNoMenuRow &&
            !result.dismissed && !result.cancelled)
            return std::nullopt;
        if (!app.nativeRowMenu.open())
            hanabi::surface::drawn_menu_restore_focus(
                ctx, app.rowMenuFocusBefore, result.eater_id, result.activated_entity);
        app.close_row_menu();
        if (result.activated == hanabi::surface::kNoMenuRow || picked.empty())
            return std::string();
        return picked;
    }

    // A board row appears only while the board holds real data. The Spaces
    // list is that data here; every other panel carves the catalog itself,
    // empty catalog included, because an empty list is its answer.
    static bool panel_draws(const AppComponent& app, const std::string& id) {
        return id != "spaces" || spaces_hold_data(app);
    }

    void select_panel(AppComponent& app, const std::string& id) {
        if (id == "spaces") {
            // A board, not a carve: the pane opens and the sidebar selection
            // stays exactly where it was.
            if (!spaces_hold_data(app)) return;
            app.requestOpenTab = model::surface_tab_id(model::Surface::Spaces);
            app.requestOpenTabKeep = true;
            app.view = SmartView::Chat;
            return;
        }
        if (id == "settings") {
            app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
            app.requestOpenTabKeep = true;
            return;
        }
        // In Settings the shelf is how the reader gets back, so a panel
        // click also returns the pane to a conversation -- the nearest
        // tab in this group, Settings left open behind it. Recording the
        // panel alone gave no feedback at all, because showSettings keeps
        // the settings list in the lower half and lights no panel. With
        // Settings as the only tab there's nothing to return to, so
        // closing it is the way back to Home.
        if (app.showSettings) {
            const std::string settingsId =
                model::surface_tab_id(model::Surface::Settings);
            std::string back;
            if (const auto* strip = find_singleton<TabStripComponent>()) {
                int at = -1;
                int settingsGroup = app.focusedPane;
                for (auto tabId : strip->tabOrder) {
                    auto o = EntityHelper::getEntityForID(tabId);
                    if (o.valid() && o->has<Tab>() &&
                        o->get<Tab>().sessionId == settingsId)
                        settingsGroup = o->get<Tab>().group;
                }
                std::vector<std::string> group;
                for (auto tabId : strip->tabOrder) {
                    auto o = EntityHelper::getEntityForID(tabId);
                    if (!o.valid() || !o->has<Tab>()) continue;
                    if (o->get<Tab>().group != settingsGroup) continue;
                    if (o->get<Tab>().sessionId == settingsId)
                        at = static_cast<int>(group.size());
                    group.push_back(o->get<Tab>().sessionId);
                }
                for (int d = 1; back.empty() && d < static_cast<int>(group.size()); ++d)
                    for (int i : {at - d, at + d})
                        if (i >= 0 && i < static_cast<int>(group.size()) &&
                            group[static_cast<std::size_t>(i)] != settingsId) {
                            back = group[static_cast<std::size_t>(i)];
                            break;
                        }
            }
            if (!back.empty()) {
                app.requestOpenTab = back;
                app.requestOpenTabKeep = true;
            } else {
                app.requestCloseActiveTab = true;
            }
        }
        app.sidebarPanel = id;
        Settings::get().set_sidebar_panel(id);
        app.savedViewId.clear();
        Settings::get().set_selected_view("");
        app.subagentSidebarOpen = false;
        if (app.bulk.selecting) {
            app.bulk.requestEnd = true;
            app.bulk.endReason = "panel";
        }
    }

    // The Saved views dropdown: every view the reader made, then the doors
    // to save the current filter or clear the lit one. Custom views don't
    // draw as panel rows whatever they hold.
    void render_saved_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
        hanabi::prof::Scope _p("sidebar.saved_menu");
        auto& store = Settings::get().saved_views_mut();
        std::vector<hanabi::surface::MenuItem> items;
        {
            hanabi::surface::MenuItem head{"Saved views", "saved_menu_head", false, true};
            items.push_back(std::move(head));
        }
        bool any = false;
        const auto hooks = search_hooks(app);
        if (!savedMenuKey_.matches(app.sessionCatalogRevision, hooks.revision,
                                   store.shelves())) {
            // Facts once a row, every view judged in that pass. The old
            // shape enriched the whole catalog once per view on every frame
            // the menu stood open.
            savedMenuCounts_.clear();
            std::vector<const hanabi::views::SavedView*> views;
            for (const auto& v : store.shelves())
                if (!v.builtIn && !v.hidden) views.push_back(&v);
            const auto now = static_cast<std::int64_t>(std::time(nullptr));
            for (const auto& row : app.sessions) {
                auto facts = model::search_facts(row);
                if (hooks.enrich) hooks.enrich(row, facts);
                for (const auto* v : views) {
                    if (!hanabi::views::keeps(*v, row, facts, now)) continue;
                    if (v->badge == "unread" && !facts.unread) continue;
                    ++savedMenuCounts_[v->id];
                }
            }
            savedMenuKey_.store(app.sessionCatalogRevision, hooks.revision,
                                store.shelves());
        }
        for (const auto& v : store.shelves()) {
            if (v.builtIn || v.hidden) continue;
            any = true;
            const int count = savedMenuCounts_[v.id];
            hanabi::surface::MenuItem m{
                (app.savedViewId == v.id ? "\xe2\x9c\x93 " : "   ") + v.name +
                    (count > 0 ? "   " + std::to_string(count) : ""),
                "saved_menu_" + v.id, false, false};
            m.action_id = "view:" + v.id;
            items.push_back(std::move(m));
        }
        if (!any) {
            hanabi::surface::MenuItem m{"No saved views yet", "saved_menu_empty", false, true};
            items.push_back(std::move(m));
        }
        items.push_back(hanabi::surface::MenuItem::divider("saved_menu_rule"));
        if (!app.savedViewId.empty()) {
            for (const auto& [label, action] :
                 std::vector<std::pair<const char*, const char*>>{
                     {"Edit saved view\xe2\x80\xa6", "edit"},
                     {"Duplicate", "duplicate"},
                     {"Copy as Search", "copy_search"},
                     {"Hide", "hide"},
                     {"Clear saved view", "clear"}}) {
                hanabi::surface::MenuItem m{label, std::string("saved_menu_") + action,
                                            false, false};
                m.action_id = action;
                items.push_back(std::move(m));
            }
        }
        {
            hanabi::surface::MenuItem m{"Save current filter as view\xe2\x80\xa6",
                                        "saved_menu_save", false, false};
            m.action_id = "save";
            items.push_back(std::move(m));
        }
        {
            hanabi::surface::MenuItem m{"Manage views\xe2\x80\xa6", "saved_menu_manage",
                                        false, false};
            m.action_id = "manage";
            items.push_back(std::move(m));
        }
        const auto picked = run_simple_menu(ctx, uiRoot, app, "saved", "saved_menu",
                                            "SAVED VIEWS", items, 8895);
        if (!picked || picked->empty()) return;
        if (picked->rfind("view:", 0) == 0) {
            app.savedViewId = picked->substr(5);
            Settings::get().set_selected_view(app.savedViewId);
            // A view stands on the panel it was saved from; selecting one
            // clears the live search, because the query is in the view now.
            if (const auto* v = store.find(app.savedViewId)) {
                const std::string panel =
                    v->scope == hanabi::views::Scope::Archived ? "archived"
                    : v->scope == hanabi::views::Scope::Pinned ? "pinned"
                    : v->scope == hanabi::views::Scope::Snoozed ? "snoozed"
                    : v->scope == hanabi::views::Scope::Automations ? "automations"
                    : v->scope == hanabi::views::Scope::Spaces ? "spaces"
                    : v->attention == hanabi::views::Attention::Blocked ? "blocked"
                    : v->attention == hanabi::views::Attention::Review ? "review"
                                                                        : "home";
                app.sidebarPanel = panel;
                Settings::get().set_sidebar_panel(panel);
            }
            app.searchQuery.clear();
            app.subagentSidebarOpen = false;
        } else if (*picked == "clear") {
            select_panel(app, "home");
        } else if (*picked == "edit") {
            open_view_editor(app, app.savedViewId);
        } else if (*picked == "duplicate") {
            if (const auto id = store.duplicate(app.savedViewId); !id.empty())
                Settings::get().save_views();
        } else if (*picked == "copy_search") {
            if (const auto* v = store.find(app.savedViewId)) app.searchQuery = v->query;
        } else if (*picked == "hide") {
            store.set_hidden(app.savedViewId, true);
            Settings::get().save_views();
            select_panel(app, "home");
        } else if (*picked == "manage") {
            app.settingsPane = "custom-views";
            app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
            app.requestOpenTabKeep = true;
        } else if (*picked == "save") {
            open_view_editor(app);
        }
    }

    void open_save_view_prompt(AppComponent& app) {
        const auto& store = Settings::get().saved_views();
        const hanabi::views::SavedView* current = store.find(app.sidebarPanel);
        if (current == nullptr) current = &store.resolve(std::nullopt);
        app.renameSessionId = model::kSaveViewPrompt;
        app.renameDraft =
            hanabi::views::derived_name(*current, app.currentWorkspace, app.searchQuery);
        app.renameError.clear();
        app.renameOpen = true;
    }

    // Manage, from the hidden line: bring a panel back, or restore the
    // defaults. Custom hidden views don't raise this count and aren't here.
    void render_manage_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
        auto& store = Settings::get().saved_views_mut();
        std::vector<hanabi::surface::MenuItem> items;
        for (const auto* def : store.hidden_panels()) {
            hanabi::surface::MenuItem m{"Show " + def->name, "manage_show_" + def->id,
                                        false, false};
            m.action_id = "show:" + def->id;
            items.push_back(std::move(m));
        }
        if (store.has_deleted_built_ins()) {
            items.push_back(hanabi::surface::MenuItem::divider("manage_rule"));
            hanabi::surface::MenuItem m{"Restore Default Views", "manage_restore", false, false};
            m.action_id = "restore";
            items.push_back(std::move(m));
        }
        const auto picked = run_simple_menu(ctx, uiRoot, app, "manage", "manage_menu",
                                            "SIDEBAR PANELS", items, 8896);
        if (!picked || picked->empty()) return;
        if (picked->rfind("show:", 0) == 0) {
            if (store.show_panel(picked->substr(5))) Settings::get().save_views();
        } else if (*picked == "restore") {
            if (store.restore_defaults() > 0) Settings::get().save_views();
        }
    }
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
    // The one Filter button's menu. Grouping and sorting live here rather
    // than only in Settings, hidden panels recover from here too, and the
    // title-shape "scheduled threads" guess the reference doesn't have is
    // gone.
    void render_list_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
        hanabi::prof::Scope _p("sidebar.list_menu");
        const std::string active = hanabi::sidebar_query::last_active_value(app.searchQuery);
        const bool isDate = !active.empty() && active != "today" && active != "yesterday";
        // Checked is a menu state, not words in the label: AppKit puts
        // the check in its gutter, and the drawn menu does the same.
        bool ticked = false;
        const auto tick = [&ticked](std::string label, bool on) {
            ticked = on;
            return label;
        };
        std::vector<hanabi::surface::MenuItem> items;
        const auto add = [&](std::string label, const char* dbg, const std::string& action,
                             bool disabled = false) {
            hanabi::surface::MenuItem m{std::move(label), dbg, false, disabled};
            m.action_id = action;
            m.checked = ticked;
            ticked = false;
            items.push_back(std::move(m));
        };
        const auto addc = [&](std::string label, std::string dbg,
                              const std::string& action, bool on,
                              bool disabled = false) {
            hanabi::surface::MenuItem m{std::move(label), std::move(dbg), false, disabled};
            m.action_id = action;
            m.checked = on;
            items.push_back(std::move(m));
        };
        const auto section = [&](const char* label, const char* dbg) {
            hanabi::surface::MenuItem m{label, dbg, false, true};
            m.header = true;
            items.push_back(std::move(m));
        };
        const auto submenu = [&](const char* label, const char* dbg,
                                 std::vector<std::pair<std::string, std::string>> leaves) {
            hanabi::surface::MenuItem m{label, dbg, false, false};
            m.action_id = dbg;
            for (auto& [text, action] : leaves) {
                hanabi::surface::MenuLeaf l;
                l.label = std::move(text);
                l.debug_name = std::string(dbg) + "_" + action;
                l.action_id = std::move(action);
                m.children.push_back(std::move(l));
            }
            items.push_back(std::move(m));
        };
        add(app.bulk.selecting ? std::string("Done selecting") : std::string("Select threads\xe2\x80\xa6"),
            "list_menu_select", "select");
        items.push_back(hanabi::surface::MenuItem::divider("list_menu_select_rule"));
        const std::string grouping = Settings::get().get_session_grouping();
        section("Group by", "list_menu_group");
        for (const auto& [label, value] :
             std::vector<std::pair<const char*, const char*>>{
                 {"Nothing (flat list)", "flat"}, {"Status", "status"},
                 {"Folder (web app)", "folder"}, {"Space (Metamate)", "space"},
                 {"Origin (where it started)", "origin"},
                 {"Node (attached machine)", "node"}})
            addc(label, std::string("list_menu_group_group:") + value, std::string("group:") + value,
                 grouping == value);
        items.push_back(hanabi::surface::MenuItem::divider("list_menu_group_rule"));
        const model::Grouping g = model::grouping_from(grouping);
        add(tick(g == model::Grouping::Folder ? "Only threads in no folder"
                 : g == model::Grouping::Node  ? "Only threads on no node"
                 : g == model::Grouping::Space ? "Only threads in no Space (Personal)"
                 : g == model::Grouping::Status
                       ? "Only ungrouped \xe2\x80\x94 every thread has a status"
                 : g == model::Grouping::Origin
                       ? "Only ungrouped \xe2\x80\x94 every thread has an origin"
                       : "Only ungrouped \xe2\x80\x94 nothing is grouped",
                 Settings::get().get_only_ungrouped()),
            "list_menu_only_ungrouped", "only_ungrouped",
            !model::grouping_has_ungrouped(g));
        add(tick("Needs you first", Settings::get().get_needs_you_first()),
            "list_menu_needs_first", "needs_first");
        const std::string sort = Settings::get().get_sort_order();
        section("Sort by", "list_menu_sort");
        for (const auto& [label, value] :
             std::vector<std::pair<const char*, const char*>>{
                 {"Recent activity", "activity"}, {"Oldest first", "oldest"},
                 {"Newest created first", "newest"}})
            addc(label, std::string("list_menu_sort_sort:") + value, std::string("sort:") + value,
                 sort == value);
        items.push_back(hanabi::surface::MenuItem::divider("list_menu_rule"));
        // Show only rows rewrite search tokens, so they light the count
        // pill and can be saved as a view. Choosing and typing are one act.
        section("Show only", "list_menu_show_only");
        for (const auto& [label, token] :
             std::vector<std::pair<const char*, const char*>>{
                 {"My sessions", "is:mine"}, {"Unread", "is:unread"},
                 {"Running", "is:running"}, {"Needs me", "is:needs-me"},
                 {"Pinned", "is:pinned"}})
            addc(label, std::string("list_menu_show_only_token:") + token, std::string("token:") + token,
                 hanabi::sidebar_query::has_token(app.searchQuery, token));
        add(tick("Include sub-agents", Settings::get().get_search_include_subagents()),
            "list_menu_include_subagents", "include_subagents");
        add(tick("Search content", Settings::get().get_search_content()),
            "list_menu_search_content", "search_content");
        add(tick("Include settings", Settings::get().get_search_include_settings()),
            "list_menu_include_settings", "include_settings");
        add(tick("Include archived", Settings::get().get_search_include_archived()),
            "list_menu_include_archived", "include_archived");
        section("Show on rows", "list_menu_show_on_rows");
        {
            const Settings& marks = Settings::get();
            for (const auto& [label, action, on] :
                 std::vector<std::tuple<const char*, const char*, bool>>{
                     {"Pin", "mark:pin", marks.get_mark_pin()},
                     {"Sub-agent total", "mark:subagent_total",
                      marks.get_mark_subagent_total()},
                     {"Working sub-agents", "mark:working_subagents",
                      marks.get_mark_working_subagents()},
                     {"Last updated", "mark:last_updated",
                      marks.get_mark_last_updated()},
                     {"Status marks", "mark:status", marks.get_mark_status()},
                     {"Muted bell", "mark:muted_bell", marks.get_mark_muted_bell()},
                     {"Archive mark", "mark:archive", marks.get_mark_archive()}})
                addc(label, std::string("list_menu_") + action, action, on);
        }
        section("Last active", "list_menu_last_active");
        add(tick("Any time", active.empty()), "list_menu_any_time", "any");
        add(tick("Today", active == "today"), "list_menu_today", "today");
        add(tick("Yesterday", active == "yesterday"), "list_menu_yesterday", "yesterday");
        add(tick("Last 3 days", active == "3d"), "list_menu_last_3", "last:3d");
        add(tick("Last 7 days", active == "7d"), "list_menu_last_7", "last:7d");
        add(tick("Last 30 days", active == "30d"), "list_menu_last_30", "last:30d");
        add(tick(isDate && active.find('d') == std::string::npos
                     ? "On " + active + "\xe2\x80\xa6"
                     : std::string("Choose date\xe2\x80\xa6"),
                 isDate && active.find('d') == std::string::npos),
            "list_menu_choose_date", "date");
        // These three still live here because their reference homes -- the
        // menu-bar chips for automations and sub-agents -- don't exist yet.
        // They sit below the reference's own sections rather than breaking
        // the order a reader sees first.
        add(tick("Show hidden sessions", Settings::get().get_show_hidden_sessions()),
            "list_menu_hidden", "hidden");
        add(tick(app.automationCount == 0
                     ? std::string("Automations \xc2\xb7 none")
                     : "Automations \xc2\xb7 " + std::to_string(app.automationCount),
                 app.showAutomation),
            "list_menu_automations", "automations");
        add(tick("Show sub-agents", app.subagentSidebarOpen), "list_menu_subagents",
            "subagents");
        add("Open search panel", "list_menu_search_panel", "search_panel");
        auto& store = Settings::get().saved_views_mut();
        add("Save Current Filter As\xe2\x80\xa6", "list_menu_save", "save");
        if (store.has_deleted_built_ins())
            add("Restore Default Views", "list_menu_restore", "restore");
        if (!store.hidden_panels().empty()) {
            std::vector<std::pair<std::string, std::string>> leaves;
            for (const auto* def : store.hidden_panels())
                leaves.emplace_back("Show " + def->name, "show:" + def->id);
            submenu("Hidden views", "list_menu_hidden_views", std::move(leaves));
        }

        const auto picked = run_simple_menu(ctx, uiRoot, app, "list", "list_menu",
                                            "FILTER", items, 8893);
        if (!picked || picked->empty()) return;
        const std::string& a = *picked;
        namespace sq = hanabi::sidebar_query;
        if (a == "select") {
            if (app.bulk.selecting) {
                app.bulk.requestEnd = true;
                app.bulk.endReason = "menu";
            } else app.bulk.selecting = true;
        } else if (a.rfind("group:", 0) == 0) {
            Settings::get().set_session_grouping(a.substr(6));
            app.sidebarGroupingOverride.clear();
        } else if (a.rfind("sort:", 0) == 0) {
            Settings::get().set_sort_order(a.substr(5));
        } else if (a == "only_ungrouped") {
            Settings::get().set_only_ungrouped(!Settings::get().get_only_ungrouped());
        } else if (a == "needs_first") {
            Settings::get().set_needs_you_first(!Settings::get().get_needs_you_first());
        } else if (a.rfind("mark:", 0) == 0) {
            Settings& marks = Settings::get();
            const std::string mark = a.substr(5);
            if (mark == "pin") marks.set_mark_pin(!marks.get_mark_pin());
            else if (mark == "subagent_total")
                marks.set_mark_subagent_total(!marks.get_mark_subagent_total());
            else if (mark == "working_subagents")
                marks.set_mark_working_subagents(!marks.get_mark_working_subagents());
            else if (mark == "last_updated")
                marks.set_mark_last_updated(!marks.get_mark_last_updated());
            else if (mark == "status") marks.set_mark_status(!marks.get_mark_status());
            else if (mark == "muted_bell")
                marks.set_mark_muted_bell(!marks.get_mark_muted_bell());
            else if (mark == "archive") marks.set_mark_archive(!marks.get_mark_archive());
        } else if (a.rfind("token:", 0) == 0) {
            app.searchQuery = sq::toggled_token(app.searchQuery, a.substr(6));
        } else if (a == "include_subagents") {
            Settings::get().set_search_include_subagents(
                !Settings::get().get_search_include_subagents());
            app.requestSubagentRefresh = true;
        } else if (a == "search_content") {
            Settings::get().set_search_content(!Settings::get().get_search_content());
        } else if (a == "include_settings") {
            Settings::get().set_search_include_settings(
                !Settings::get().get_search_include_settings());
        } else if (a == "include_archived") {
            Settings::get().set_search_include_archived(
                !Settings::get().get_search_include_archived());
        } else if (a.rfind("last:", 0) == 0) {
            app.searchQuery = sq::with_last_active(app.searchQuery, a.substr(5));
        } else if (a == "search_panel") {
            app.requestOpenTab =
                model::surface_tab_id(model::Surface::Search, app.searchQuery);
            app.requestOpenTabKeep = true;
        } else if (a == "automations") {
            app.showAutomation = !app.showAutomation;
        } else if (a == "subagents") {
            app.subagentSidebarOpen = !app.subagentSidebarOpen;
            Settings::get().set_subagent_sidebar_open(app.subagentSidebarOpen);
            app.requestSubagentRefresh = app.subagentSidebarOpen;
        } else if (a == "hidden") {
            Settings::get().set_show_hidden_sessions(
                !Settings::get().get_show_hidden_sessions());
        } else if (a == "any") {
            app.searchQuery = sq::with_last_active(app.searchQuery, "");
        } else if (a == "today" || a == "yesterday") {
            app.searchQuery = sq::with_last_active(app.searchQuery, a);
        } else if (a == "date") {
            app.renameOpen = true;
            app.renameSessionId = std::string(model::kLastActiveDatePrompt);
            app.renameDraft = isDate ? active : std::string();
            app.renameError.clear();
        } else if (a.rfind("show:", 0) == 0) {
            if (store.show_panel(a.substr(5))) Settings::get().save_views();
        } else if (a == "save") {
            open_save_view_prompt(app);
        } else if (a == "restore") {
            if (store.restore_defaults() > 0) Settings::get().save_views();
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
        const std::string viewId = target->id;
        const std::string viewName = target->name;
        const bool builtIn = target->builtIn;
        std::vector<hanabi::surface::MenuItem> items;
        const auto add = [&](std::string label, const char* dbg, const char* action,
                             bool destructive = false) {
            hanabi::surface::MenuItem m{std::move(label), dbg, destructive, false};
            m.action_id = action;
            items.push_back(std::move(m));
        };
        // Built-ins are locked: launch seeding replaces them with the app's
        // definition, so there's no rename or edit to offer. Hiding one is
        // real, and the hidden line is the way back.
        if (!builtIn) add("Rename\xe2\x80\xa6", "view_menu_rename", "rename");
        if (builtIn) {
            add("Hide", "view_menu_hide", "hide");
            add("Move Up", "view_menu_move_up", "move_up");
            add("Move Down", "view_menu_move_down", "move_down");
        } else {
            add("Delete", "view_menu_delete", "delete", true);
        }
        add(viewId == "home" ? "Save Home as view\xe2\x80\xa6"
                             : "Save Current Filter As\xe2\x80\xa6",
            "view_menu_save_current", "save_current");
        if (store.has_deleted_built_ins())
            add("Restore Default Views", "view_menu_restore_defaults", "restore_defaults");

        const auto picked = run_simple_menu(ctx, uiRoot, app, "view:" + viewId,
                                            "view_menu", "VIEW", items, 8891);
        if (!picked || picked->empty()) return;
        if (*picked == "rename") {
            app.renameOpen = true;
            app.renameSessionId = std::string(model::kRenameViewPrefix) + viewId;
            app.renameDraft = viewName;
            app.renameError.clear();
        } else if (*picked == "hide" || *picked == "delete") {
            delete_view(app, store, viewId);
        } else if (*picked == "move_up" || *picked == "move_down") {
            if (store.move_panel(viewId, *picked == "move_up" ? -1 : 1))
                Settings::get().save_views();
        } else if (*picked == "save_current") {
            open_save_view_prompt(app);
        } else if (*picked == "restore_defaults") {
            if (store.restore_defaults() > 0) Settings::get().save_views();
        }
    }

    // Delete a shelf, and move off it if it was the one being shown --
    // resolved through the store rather than assumed to be Home, so this
    // stays right if Home is gone too (the store's resolve already answers
    // that case; there is no second opinion here). The selection is
    // persisted with the store so a restart lands on the same shelf.
    void delete_view(AppComponent& app, hanabi::views::Store& store,
                     const std::string& viewId) {
        const hanabi::views::SavedView* v = store.find(viewId);
        if (v == nullptr) return;
        const bool wasLit = v->builtIn ? (app.savedViewId.empty() && app.sidebarPanel == viewId)
                                       : app.savedViewId == viewId;
        if (!store.remove(viewId)) return;
        Settings::get().save_views();
        if (wasLit) select_panel(app, "home");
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
    static constexpr float kSbTitlebarH = 32.0f;
    static constexpr float kSbStripH = 0.0f;
    static constexpr float kSbViewsTopPad = 8.0f;
    static constexpr float kSbViewRowH = 31.0f;  // 29 wash + 2 gap
    // The selected fill is shorter than the pitch and rounded; both measured
    // off the reference (fill y69..97 inside a row starting at 68, first row
    // x3..276 against a middle of x0..278).
    static constexpr float kSbViewFillInset = 2.0f;
    // Where the fill's own box starts inside the pitch, and how far its
    // content is padded from that box's top. They move in opposite directions
    // by design: the fill was a pixel above the reference's while the label,
    // the icon and the row's whole content were exactly on it, so the two have
    // to be adjusted together or a fix to one is a regression in the other.
    static constexpr float kSvFillTop = 0.0f;
    static constexpr float kSvPadTop = 7.0f;
    // The pitch stays 32 even though the reference's own is ~32.2: it is a
    // SwiftUI layout captured at 2x and halved, so its rows sit on fractional
    // rows that no integer pitch matches -- 32 puts Blocked and Review exactly
    // right and Archived 1px high, 32.2 the other way round. 32 wins because
    // this constant ALSO sets where the session list starts, and a fractional
    // pitch moved every row of the list a pixel down: sidebar 10.89% -> 13.01%,
    // list 14.25% -> 17.18%. Six view rows are not worth twenty list rows.
    static constexpr float kSbViewFillRadius = 6.0f;
    static constexpr float kSbHiddenH = 26.0f;
    static constexpr float kSbSavedH = 38.0f;  // 5 + 28 + 5
    static constexpr float kSbSectionH = 25.0f;
    static constexpr float kSbRuleH = theme::chrome::SPACE_1;
    static constexpr float kSbSearchH = 37.0f;
    static constexpr float kSbFieldH = 27.0f;
    static constexpr float kSbListGap = 8.0f;
    static constexpr float kSbFooterH = theme::chrome::HIT;
    static constexpr float kSbInset = 8.0f;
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
    static constexpr float kRailIconInset = 3.0f;
    static constexpr float kRailIconSlot = 28.0f;
    // Defect #2: cap the rows shown in an expanded group at kBucketCap; beyond
    // that a "Show N more…" expander row is rendered instead of the full wall,
    // so no single time-bucket / folder dumps a 90-row scroll-pit on first
    // open. 12 fills a typical viewport-worth of rows while staying scannable.
    // The expander row is given a fixed id offset near the TOP of a group's
    // id slot so it never collides with a capped body row (base+1..base+12).
    static constexpr int kBucketCap = 1 << 30;  // ordinary sections are not capped
    static constexpr int kMoreRowIdOffset = 199;
    static constexpr int kSpacerAboveIdOffset = 197;
    static constexpr int kSpacerBelowIdOffset = 198;
    // One row, measured on the preview crop rather than argued from a
    // placeholder: the section band is 25, the rows under it pitch at 25,
    // and a panel wash is 29 with 7 above and below the same 15pt title
    // line (5 + 15 + 5 here, 7 + 15 + 7 there, 6 + 15 + 6 in the search
    // field). The reference's measuredHeight of 34 is an estimate for
    // layout, not the drawn height, and hardcoding it made every row nine
    // points too tall.
    static constexpr float kRowHeight = 25.0f;
    // The snippet line a row grows while the list is being searched.
    static constexpr float kSnippetH = 16.0f;
    // A session row's left inset and its leading status-glyph slot. Puffin puts
    // the glyph's centre at x=15.5 and the title's first ink at x=28, so the
    // slot is 13 wide from kSbInset.
    static constexpr float kRowLeftInset = kSbInset;
    static constexpr float kGlyphW = 16.0f;   // leading mark slot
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
    // Where the scrollable list starts this frame. The column above it is
    // no longer a fixed six rows -- panels can be hidden, Multiplexes come
    // and go, a failure card stands or doesn't -- so for_each_with measures
    // the real stack each frame and this reads that one answer.
    float columnTop_ = 0.0f;
    float scroll_top_offset(bool = true) const { return columnTop_; }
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
    // The answer now caches on catalog revision, snoozes and visibility
    // rules. That was not safe to assume when this was one pass, but every
    // catalog writer -- replacement, star, archive, mute, modes and attach
    // facts -- bumps the revision, and the buckets already trust it for
    // the list itself. A badge therefore cannot outlive the rows it counted.
    using ViewCounts = model::PanelCounts;
    ViewCounts view_counts(const AppComponent& app,
                           const std::set<std::string>& snoozed) const {
        hanabi::prof::Scope _p("sidebar.view_counts");
        const auto rules = visibility_rules(app);
        if (viewCountsValid_ &&
            viewCountsRevision_ == app.sessionCatalogRevision &&
            viewCountsSnoozed_ == snoozed &&
            viewCountsRules_.showHidden == rules.showHidden &&
            viewCountsRules_.hidePattern == rules.hidePattern &&
            viewCountsRules_.showAutomation == rules.showAutomation)
            return viewCounts_;
        ViewCounts c;
        for (const auto& s : app.sessions) {
            if (model::is_archived(s) || snoozed.count(s.id) > 0) continue;
            if (!model::sidebar_visible(s, rules)) continue;
            if (model::in_blocked_view(s)) ++c.blocked;
            else if (model::in_review_view(s)) ++c.review;
        }
        c.home = c.blocked + c.review;
        viewCountsRevision_ = app.sessionCatalogRevision;
        viewCountsSnoozed_ = snoozed;
        viewCountsRules_ = rules;
        viewCounts_ = c;
        viewCountsValid_ = true;
        return c;
    }
    // One vocabulary, shared with the tab strip: ecs::model::StatusGlyph.
    using SidebarGlyph = ecs::model::StatusGlyph;
    static constexpr float kCountTextPad = 6.0f;
    // The library's own label inset, by its own name since upstream cc26cbc.
    static constexpr float kAhTextInset = afterhours::ui::kTextInset;
    // Counts wear the code face, because the library has no tabular-digit
    // feature to ask the chrome face for: a proportional 1 is narrower than
    // a 4, so ages and tallies wobbled by a point or two down columns that
    // should line up. The size goes through the mono face's own metrics, or
    // a stated 12 would draw under 12, and the call sites below measure in
    // this same face rather than reusing a proportional advance.
    static float count_font_px() {
        return theme::type::mono_chrome_points(theme::type::CHROME_BODY_PT);
    }
    static constexpr float kBadgeD = 17.0f;
    static float badge_font_px() { return count_font_px(); }
    static constexpr float kBadgeLift = 2.0f;
    static constexpr float kBadgePadX = 5.0f;
    // One attention pill, one size. The rail used to draw a smaller badge
    // than the expanded row, which read as two designs for one count; both
    // now price the same 12pt semibold mono digits in the same pill, so a
    // digit is a 17pt circle and a longer count keeps its 5pt sides.
    static float badge_width(const std::string& text) {
        if (text.size() <= 1) return kBadgeD;
        return std::max(kBadgeD, std::ceil(theme::text_px_mono(text, badge_font_px(),
                                                              theme::type::EMPHASIS)) +
                                     2.0f * kBadgePadX + 2.0f);
    }

    // A count with words around it, through numeric_text: only the number
    // tokens take the code face, so "active 3" doesn't turn into code
    // wholesale. The row's left padding is the inset the one label it
    // replaces drew with, or splitting a count out would slide the line
    // five points left of its neighbours. Callers keep the whole reading as
    // the container's accessible name, because a screen reader shouldn't
    // get the fragments either.
    static ComponentConfig count_row(float width, float height) {
        return ComponentConfig{}
            .with_size(ComponentSize{pixels(width), pixels(height)})
            .with_padding(Padding{.left = pixels(kAhTextInset)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f);
    }
    // A section header's name and tally. The name is the reader's own text,
    // so it stays one chrome label whatever digits it holds, and it gives
    // way first: a long folder name used to ellipsize the count away with
    // it, which is the one part of the header a reader scans for. `tally`
    // arrives whole (" (173 of 520)") or empty where a section shows none,
    // in a row of its own so its runs can't collide with the name's slot.
    static void render_section_title(UIContext<InputAction>& ctx, Entity& row,
                                     const std::string& name,
                                     const std::string& tally, float width,
                                     float height, theme::Color ink) {
        const float tallyW =
            tally.empty() ? 0.0f
                          : std::ceil(numeric_text::width(
                                tally, theme::type::CHROME_BODY_PT, false,
                                theme::type::EMPHASIS)) +
                                4.0f;  // the renderer rounds each run up
        const float nameW = std::min(
            std::ceil(theme::text_px(name, theme::type::CHROME_BODY,
                                     theme::type::EMPHASIS)),
            std::max(1.0f, width - kAhTextInset - tallyW));
        div(ctx, mk(row, 1),
            ComponentConfig{}
                .with_label(name)
                .with_size(ComponentSize{pixels(nameW), pixels(height)})
                .with_text_inset(0.0f, 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(theme::type::CHROME_BODY)
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("sb_section_name"));
        if (tally.empty()) return;
        auto counts = div(ctx, mk(row, 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(tallyW), pixels(height)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sb_section_tally"));
        numeric_text::render(ctx, counts.ent(), tally, height, ink,
                             theme::type::CHROME_BODY_PT, false,
                             theme::type::EMPHASIS);
    }
    static float view_label_px() { return theme::type::CHROME_BODY; }
    static constexpr float kViewIconPx = 14.0f;
    static constexpr float kViewLabelGap = 10.0f;
    static float views_head_px() { return theme::type::LABEL; }
    static float search_px() { return theme::type::ROW; }

    static SidebarGlyph sidebar_glyph(const api::SessionSummary& s) {
        return ecs::model::status_glyph(s);
    }

    // The reader's row-mark choices, gathered once per row so the draw and
    // the width budget below can't read different answers.
    static model::RowMarkChoices row_mark_choices() {
        const Settings& s = Settings::get();
        return {s.get_mark_status(),          s.get_mark_pin(),
                s.get_mark_muted_bell(),      s.get_mark_archive(),
                s.get_mark_last_updated(),    s.get_mark_subagent_total(),
                s.get_mark_working_subagents()};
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


    // The panel and footer glyphs the icon atlas doesn't carry, drawn from
    // primitives at the reference's slots. The atlas is Lucide; the
    // reference names system glyphs, and slots, sizes and tints are the
    // exact targets here while outlines are the closest honest drawing.
    // `bg` is the ground behind the glyph, which a crescent needs.
    static void draw_sidebar_glyph(const std::string& name, RectangleType rect,
                                   theme::Color c, theme::Color bg, float px = 14.0f) {
        const float cx = rect.x + rect.width * 0.5f;
        const float cy = rect.y + rect.height * 0.5f;
        const float u = hanabi::viewport::px(px / 14.0f);
        const float t = 1.3f * u;
        const auto line = [&](float x1, float y1, float x2, float y2, float w = 0.0f) {
            afterhours::draw_line_ex(afterhours::vec2{cx + x1 * u, cy + y1 * u},
                                     afterhours::vec2{cx + x2 * u, cy + y2 * u},
                                     w > 0 ? w * u : t, c);
        };
        const auto ring = [&](float x, float y, float rad) {
            afterhours::draw_ring_segment(cx + x * u, cy + y * u, (rad - 1.3f) * u,
                                          rad * u, 0.0f, 360.0f, 32, c);
        };
        const auto disc = [&](float x, float y, float rad, theme::Color ink) {
            afterhours::draw_ring_segment(cx + x * u, cy + y * u, 0.0f, rad * u,
                                          0.0f, 360.0f, 32, ink);
        };
        if (name == "moon") {
            disc(-1.0f, 0.5f, 6.0f, c);
            disc(2.2f, -1.2f, 5.2f, bg);
            // The two z's the reference's snooze glyph carries.
            line(3.5f, -6.0f, 6.5f, -6.0f, 1.1f); line(6.5f, -6.0f, 3.5f, -3.2f, 1.1f);
            line(3.5f, -3.2f, 6.5f, -3.2f, 1.1f);
            return;
        }
        if (name == "gears") {
            // Two gears: a ring with teeth, and a smaller one meshing it.
            const auto gear = [&](float x, float y, float rad) {
                ring(x, y, rad);
                for (int i = 0; i < 8; ++i) {
                    const float a = static_cast<float>(i) * 0.785398f;
                    line(x + std::cos(a) * rad, y + std::sin(a) * rad,
                         x + std::cos(a) * (rad + 1.6f), y + std::sin(a) * (rad + 1.6f), 1.6f);
                }
                disc(x, y, 1.2f, c);
            };
            gear(-2.4f, -2.4f, 3.2f);
            gear(3.4f, 3.4f, 2.5f);
            return;
        }
        if (name == "people") {
            ring(-2.2f, -2.6f, 2.6f);
            afterhours::draw_ring_segment(cx - 2.2f * u, cy + 6.4f * u, 3.7f * u, 5.0f * u,
                                          180.0f, 360.0f, 24, c);
            ring(3.6f, -2.2f, 2.1f);
            afterhours::draw_ring_segment(cx + 3.8f * u, cy + 6.2f * u, 2.7f * u, 4.0f * u,
                                          200.0f, 360.0f, 20, c);
            return;
        }
        if (name == "eye_slash") {
            afterhours::draw_ring_segment(cx, cy + 2.0f * u, 5.8f * u, 7.0f * u,
                                          195.0f, 345.0f, 24, c);
            afterhours::draw_ring_segment(cx, cy - 2.0f * u, 5.8f * u, 7.0f * u,
                                          15.0f, 165.0f, 24, c);
            disc(0.0f, 0.0f, 2.0f, c);
            line(-6.5f, 6.5f, 6.5f, -6.5f, 1.4f);
            return;
        }
        if (name == "bookmark") {
            line(-4.0f, -6.5f, 4.0f, -6.5f); line(4.0f, -6.5f, 4.0f, 6.5f);
            line(4.0f, 6.5f, 0.0f, 3.2f); line(0.0f, 3.2f, -4.0f, 6.5f);
            line(-4.0f, 6.5f, -4.0f, -6.5f);
            return;
        }
        if (name == "square_pencil") {
            // A rounded square open at the corner the pencil leaves through.
            line(-6.0f, -3.0f, -6.0f, 5.0f); line(-6.0f, 5.0f, -5.0f, 6.0f);
            line(-5.0f, 6.0f, 5.0f, 6.0f); line(5.0f, 6.0f, 6.0f, 5.0f);
            line(6.0f, 5.0f, 6.0f, -1.0f);
            line(-6.0f, -3.0f, -5.0f, -4.2f); line(-5.0f, -4.2f, 0.5f, -4.2f);
            line(-1.5f, 3.5f, 4.6f, -2.6f, 1.5f);
            line(2.8f, -4.4f, 6.4f, -6.8f, 1.5f);
            line(4.6f, -2.6f, 6.4f, -6.8f, 1.5f);
            line(-2.5f, 5.0f, -1.5f, 3.5f, 1.5f);
            return;
        }
        if (name == "folder") {
            line(-6.5f, -4.5f, -1.5f, -4.5f); line(-1.5f, -4.5f, 0.5f, -2.5f);
            line(0.5f, -2.5f, 6.5f, -2.5f); line(6.5f, -2.5f, 6.5f, 5.5f);
            line(6.5f, 5.5f, -6.5f, 5.5f); line(-6.5f, 5.5f, -6.5f, -4.5f);
            return;
        }
        if (name == "bug") {
            ring(0.0f, 1.0f, 4.2f);
            line(0.0f, -3.2f, 0.0f, 5.2f, 1.1f);
            line(-2.0f, -4.0f, -4.5f, -6.5f, 1.1f); line(2.0f, -4.0f, 4.5f, -6.5f, 1.1f);
            for (float y : {-1.5f, 1.5f, 4.0f}) {
                line(-4.0f, y, -7.0f, y - 1.5f, 1.1f);
                line(4.0f, y, 7.0f, y - 1.5f, 1.1f);
            }
            return;
        }
        if (name == "chevrons_updown") {
            line(-3.2f, -1.5f, 0.0f, -4.5f, 1.4f); line(0.0f, -4.5f, 3.2f, -1.5f, 1.4f);
            line(-3.2f, 1.5f, 0.0f, 4.5f, 1.4f); line(0.0f, 4.5f, 3.2f, 1.5f, 1.4f);
            return;
        }
        if (name == "multiplex") {
            line(-6.5f, -6.0f, 6.5f, -6.0f); line(6.5f, -6.0f, 6.5f, 6.0f);
            line(6.5f, 6.0f, -6.5f, 6.0f); line(-6.5f, 6.0f, -6.5f, -6.0f);
            line(0.0f, -6.0f, 0.0f, 6.0f, 1.1f); line(-6.5f, 0.0f, 6.5f, 0.0f, 1.1f);
            return;
        }
        if (name == "external") {
            line(-6.0f, -2.0f, -6.0f, 6.0f); line(-6.0f, 6.0f, 2.0f, 6.0f);
            line(-1.0f, 1.0f, 6.0f, -6.0f, 1.4f);
            line(1.5f, -6.0f, 6.0f, -6.0f, 1.4f); line(6.0f, -6.0f, 6.0f, -1.5f, 1.4f);
            return;
        }
        (void)hanabi::icons::draw_at(name, cx, cy, px, c);
    }

    static std::string panel_glyph(const std::string& id) {
        if (id == "home") return "home";
        if (id == "settings") return "gear";
        if (id == "blocked") return "hand";
        if (id == "review") return "check_circle";
        if (id == "pinned") return "pin";
        if (id == "archived") return "archive";
        if (id == "snoozed") return "moon";
        if (id == "automations") return "gears";
        if (id == "spaces") return "people";
        return "sliders";
    }

    model::VisibilityRules visibility_rules(const AppComponent& app) const {
        model::VisibilityRules rules;
        rules.showHidden = Settings::get().get_show_hidden_sessions();
        rules.hidePattern = Settings::get().get_hide_sessions_matching();
        rules.showAutomation = app.showAutomation;
        return rules;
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
        if (app.rowMenuOpen || app.messageMenuOpen || app.paletteOpen || app.renameOpen ||             app.companionCovers || app.showShortcuts || app.showBugReport)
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
        // here misses it. A mouse edge ON THIS WIDGET is required as well,
        // and it is always last frame's, because HandleClicks runs after
        // layout and this read happens while the next frame builds. This
        // frame's edge must not stand in for it: hot hasn't been resolved
        // yet while anything builds, so mouse_in_subtree reads ROOT and
        // answers no -- which is how a tap whose press and release the
        // click latch presented on consecutive frames lost a
        // press-activated row, while a held click with a frame in between
        // worked. A keyboard fire has no edge last frame; a row that
        // re-layout slid under the pointer after another widget's click
        // was not hot at that edge.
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
                       LayoutComponent& layout, AppComponent& app, bool folded) {
        if (folded) {
            auto header = div(ctx, mk(parent, 1),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f), pixels(32)})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::FlexStart)
                    .with_justify_content(JustifyContent::FlexStart)
                    .with_padding(Padding{.top = pixels(2), .right = pixels(3),
                                          .bottom = pixels(2),
                                          .left = pixels(kRailIconInset)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("sb_header"));
            auto collapseBtn = button(ctx, mk(header.ent(), 4),
                icon_btn_sprite("panel_left", "\xc2\xbb")
                    .with_transparent_bg()
                    .with_debug_name("sb_collapse"));
            hanabi::a11y::set_name(collapseBtn.ent(), "Expand the sidebar");
            if (collapseBtn) {
                layout.sidebarCollapsed = !layout.sidebarCollapsed;
                Settings::get().set_sidebar_collapsed(layout.sidebarCollapsed);
            }
            return;
        }
        // The brand row: 32 tall, centred on the traffic lights, with its
        // content 76 in from the card so the app icon lands at window x 84,
        // clear of the lights. The wordmark drops below a 244 column.
        const float panelW = layout.sidebar.width;
        auto row = div(ctx, mk(parent, 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kSbTitlebarH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(8), .left = pixels(76)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sb_brand"));
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(25), pixels(25)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_bg([](RectangleType rc) {
                    shell::draw_rounded(rc, 6.0f, theme::accent_fill());
                    hanabi::icons::draw_at("brand", rc.x + rc.width * 0.5f,
                                           rc.y + rc.height * 0.5f, 16.0f,
                                           theme::Color{255, 255, 255, 255});
                })
                .with_debug_name("sb_brand_icon"));
        const bool wordmark = panelW >= theme::geometry::window::kWordmarkMinColumnWidth;
        const float actionsW = 28.0f * 2.0f;
        if (wordmark)
            div(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_label(product_branding::kAppName)
                    .with_size(ComponentSize{
                        pixels(std::max(20.0f, panelW - 76.0f - 8.0f - 25.0f - 8.0f - actionsW)),
                        pixels(20)})
                    .with_margin(Margin{.left = pixels(3)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_font_weight(theme::type::EMPHASIS)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("sb_brand_name"));
        else
            spacer_x(ctx, row.ent(), 2,
                     std::max(0.0f, panelW - 76.0f - 8.0f - 25.0f - actionsW));
        const theme::Color tint = theme::text_secondary();
        // Two glyphs, as the reference draws them: New Chat (a square and
        // pencil at 12, muted, in a 28 box) and the collapse toggle in its
        // 18 glyph slot. Save-view lives in the Saved views dropdown now
        // and the sub-agent list in the Filter menu, so the brand row stops
        // carrying four actions the reference never put there.
        auto newBtn = button(ctx, mk(row.ent(), 6),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(28), pixels(28)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_on_draw_fg([tint](RectangleType rc) {
                    draw_sidebar_glyph("square_pencil", rc, tint,
                                       theme::chrome::sidebar(), 15.0f);
                })
                .with_debug_name("sb_new_chat"));
        hanabi::a11y::set_name(newBtn.ent(), "New Chat (\xe2\x8c\x98N)");
        if (newBtn) app.requestNewThread = true;
        auto collapseBtn = button(ctx, mk(row.ent(), 4),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(28), pixels(28)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_on_draw_fg(hanabi::icons::draw_fg("panel_left", "", tint, 16.0f))
                .with_debug_name("sb_collapse"));
        hanabi::a11y::set_name(collapseBtn.ent(), "Collapse sidebar");
        if (collapseBtn) {
            layout.sidebarCollapsed = !layout.sidebarCollapsed;
            Settings::get().set_sidebar_collapsed(layout.sidebarCollapsed);
        }
    }

    // Whether this sidebar is wide enough to leave the sheet a readable
    // column beside it. Mirrors the sheet's own rule; below it the sheet draws
    // its own pane list and owns the window.
    static bool hosts_settings(float) {
        // Settings keeps its pane list inside its own pane now, the way
        // the reference's captures draw it. The sidebar stays whole
        // beside an open Settings tab, shelf and list both, because
        // that list is how a reader gets back to a conversation.
        return false;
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
        hanabi::ui::field_caret::align_text_input(res.ent(), ctx.theme);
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
            app.settingsFocusZone != static_cast<int>(hanabi::settings_catalog::Zone::Search)) {
            app.settingsFocusZone = static_cast<int>(hanabi::settings_catalog::Zone::Search);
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
                .with_transparent_bg()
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
                    .with_custom_hover_bg(theme::row_hover_wash())
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::DESIGN_BUTTON)
                    .with_font_weight(afterhours::colors::FontWeight::Medium)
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
        std::string version = hanabi::display_version();
        if (hanabi::test_hooks::focus_audit()) {
            version += ctx.theme.focus_ring_thickness > 0.0f ? "  ring on"
                                                             : "  ring off";
            version += focus_target_text(ctx.visual_focus_id);
        }
        div(ctx, mk(parent, 10),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(r.width), pixels(kSbFooterH)})
                .with_absolute_position()
                .with_translate(0.0f, top)
                .with_custom_background(theme::header())
                .with_roundness(0.0f)
                .with_render_layer(2)
                .with_debug_name("sb_footer"));
        div(ctx, mk(parent, 11),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(r.width), pixels(1)})
                .with_absolute_position()
                .with_translate(0.0f, top)
                .with_custom_background(theme::chrome::divider())
                .with_roundness(0.0f)
                .with_render_layer(2)
                .with_debug_name("sb_footer_rule"));
        // The version is measured, not guessed: 2d5383fb gave it a commit
        // count and hash, and a fixed 90 truncated it. The four 20pt
        // actions and the 10 trailing pad set what it may spend, with the
        // sheet's 8 spacer kept between them, so a narrow column
        // ellipsizes the version instead of running it under the buttons.
        // The focus audit is test-only and keeps its whole reading.
        const float versionRoom = std::max(0.0f, r.width - 90.0f - 8.0f -
                                                      footer_status::kFooterPadX);
        const std::string versionShown =
            hanabi::test_hooks::focus_audit()
                ? version
                : fit_to_width(version, theme::type::CAPTION, versionRoom);
        const float versionW =
            std::ceil(theme::text_px(versionShown.c_str(), theme::type::CAPTION)) +
            2.0f * footer_status::kAhTextInset;
        div(ctx, mk(parent, 12),
            ComponentConfig{}
                .with_label(versionShown)
                .with_size(ComponentSize{
                    pixels(versionW),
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
                .with_font_size(theme::type::CAPTION)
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
        // About, Memory, Bug report, Settings -- 20x24 each, caption
        // glyphs, no session count and no activity dot. About and Memory
        // are Settings panes in this client, so they route there.
        struct FootBtn {
            const char* icon;
            const char* name;
            const char* a11y;
            int id;
        };
        const FootBtn btns[4] = {
            {"info", "sb_about", "About", 13},
            {"folder", "sb_memory", "Memory", 14},
            {"bug", "sb_bug_report", "Bug report", 16},
            {"gear", "sb_settings", "Open settings", 15},
        };
        for (int k = 0; k < 4; ++k) {
            const float cx = r.width - 10.0f - 20.0f * static_cast<float>(3 - k) - 10.0f;
            const auto ep = mk(parent, btns[k].id);
            const bool hovered = ctx.was_hot(ep.first.get().id) || ctx.is_hot(ep.first.get().id) ||
                                 hanabi::test_hooks::force_hover(std::string("footer:") + btns[k].name);
            const theme::Color chip = theme::row_hover_wash();
            const std::string icon = btns[k].icon;
            auto hit = button(ctx, ep,
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(20), pixels(24)})
                    .with_absolute_position()
                    .with_translate(cx - 10.0f, top + 2.0f)
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::Color{0, 0, 0, 0})
                    .with_on_draw_bg([hovered, chip](RectangleType rr) {
                        if (!hovered) return;
                        afterhours::draw_rectangle_rounded(
                            rr, 6.0f / (0.5f * std::min(rr.width, rr.height)), 6, chip);
                    })
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.3f)
                    .with_render_layer(2)
                    .with_on_draw_fg([icon](RectangleType rc) {
                        draw_sidebar_glyph(icon, rc, theme::text_secondary(),
                                           theme::header(), 13.0f);
                    })
                    .with_debug_name(btns[k].name));
            hanabi::a11y::set_name(hit.ent(), btns[k].a11y);
            if (!hit) continue;
            if (k == 2) {
                open_bug_report(app, "sidebar");
            } else {
                if (k == 0) app.settingsRoute = "about";
                if (k == 1) app.settingsRoute = "memory";
                app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
                app.requestOpenTabKeep = true;
            }
        }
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
            .with_transparent_bg()
            .with_custom_hover_bg(theme::row_hover_wash())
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
            .with_transparent_bg()
            .with_custom_hover_bg(theme::row_hover_wash())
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
                       count_row(labelW, kSbFieldH).with_debug_name("bulk_count"));
        hanabi::a11y::set_name(lbl.ent(), detail);
        numeric_text::render(ctx, lbl.ent(), label, kSbFieldH, labelInk,
                             theme::type::CHROME_BODY_PT, false,
                             afterhours::colors::FontWeight::Regular,
                             std::max(1.0f, labelW - kAhTextInset));
        const auto verb = [&](int slot, const char* dbg, const std::string& name, bulk::Action a,
                              auto&& drawGlyph) {
            auto btn = button(ctx, mk(wrap.ent(), slot),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(iconW), pixels(kSbFieldH)})
                    .with_margin(Margin{.left = pixels(gap)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::row_hover_wash())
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
                    .with_font_size(theme::type::DESIGN_BUTTON)
                    .with_font_weight(afterhours::colors::FontWeight::Medium)
                    .with_custom_hover_bg(theme::row_hover_wash())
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
                .with_font_size(theme::type::DESIGN_BUTTON)
                .with_font_weight(afterhours::colors::FontWeight::Medium)
                .with_custom_hover_bg(theme::row_hover_wash())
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
                    .top = pixels(kSbSearchH - kSbFieldH),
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
        // The one well's paint: text at 6% over the tab ground with a 1pt
        // muted 30% border, and no caret edge while focused.
        theme::Color fieldFill = theme::wash(theme::roles().tab_ink, theme::opacity::kSearchFieldGround);
        (void)searchHot;
        theme::Color fieldBorder = theme::field_border_on(theme::chrome::sidebar());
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
                .with_custom_hover_bg(fieldFill)
                .with_border(fieldBorder, pixels(1.0f))
                .with_corner_radius(6.0f)
                .with_debug_name("sb_search"));
        s_searchFieldId = field.ent().id;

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
        float searchTextW = searchInner;
        if (hasQuery) searchTextW -= 3.0f * kSearchSlot;
        // Clamp so the text field never exceeds the pill's inner box (else the
        // NoWrap search row overflows + churns solve_violations). Prefer 40px,
        // but if the field is genuinely tiny (a sub-usable sidebar width), fall
        // back to the actual remaining width so it still can't overflow.
        if (searchTextW < 40.0f)
            searchTextW = std::max(12.0f, searchInner - (hasQuery ? kSearchSlot : 0.0f));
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
                // Escape here is the app's three steps (suggestions, query,
                // blur); the widget blurring itself made steps two and
                // three unreachable.
                .with_escape_blurs(false)
                .with_debug_name("sb_search_text"));
        hanabi::ui::field_caret::align_text_input(searchRes.ent(), ctx.theme);
        s_searchInputId = focusable_field(searchRes.ent());
        hanabi::ui::field_chrome::clear_focus_border(s_searchInputId);
        // The rail's search glyph, or Cmd+Y, opened the sidebar to type here.
        if (focusSearchNext_ || app.requestFocusSidebarSearch) {
            ctx.set_focus(focusable_field(searchRes.ent()));
            focusSearchNext_ = false;
            app.requestFocusSidebarSearch = false;
            app.searchFieldFocused = true;
        } else {
            app.searchFieldFocused =
                ctx.focus_id == s_searchInputId ||
                ctx.focus_id == searchRes.ent().id;
        }
        if (app.searchQuery != searchQueryWas_) {
            searchQueryWas_ = app.searchQuery;
            app.searchSuggestionIndex = -1;
        }

        // Clear affordance (only when a query is present): an ✕ that empties
        // the query and restores the full tree.
        if (hasQuery) {
            auto clr = button(ctx, mk(field.ent(), 3),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(18), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::row_hover_wash())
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
            auto save = button(ctx, mk(field.ent(), 5),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(18), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::row_hover_wash())
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_on_draw_fg([](RectangleType rc) {
                        draw_sidebar_glyph("bookmark", rc, theme::text_secondary(),
                                           theme::well_on(theme::chrome::sidebar()), 12.0f);
                    })
                    .with_debug_name("sb_save_view"));
            hanabi::a11y::set_name(save.ent(), "Save as view");
            if (save) open_save_view_prompt(app);
            auto panel = button(ctx, mk(field.ent(), 6),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(18), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::row_hover_wash())
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_on_draw_fg([](RectangleType rc) {
                        draw_sidebar_glyph("external", rc, theme::text_secondary(),
                                           theme::well_on(theme::chrome::sidebar()), 12.0f);
                    })
                    .with_debug_name("sb_open_search_panel"));
            hanabi::a11y::set_name(panel.ent(), "Open search panel");
            if (panel) {
                app.requestOpenTab = model::surface_tab_id(
                    model::Surface::Search, app.searchQuery);
                app.requestOpenTabKeep = true;
            }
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
    // Catalog answers the sidebar used to recompute every frame. Hooks'
    // revision covers the content index, Spaces, children, read state and
    // the calendar day; shelves compare whole, so editing a view cannot
    // leave yesterday's count or section behind.
    struct SavedCacheKey {
        std::uint64_t catalog = 0;
        std::string hooks;
        std::vector<hanabi::views::SavedView> shelves;
        bool valid = false;
        bool matches(std::uint64_t c, const std::string& h,
                     const std::vector<hanabi::views::SavedView>& v) const {
            return valid && catalog == c && hooks == h && shelves == v;
        }
        void store(std::uint64_t c, const std::string& h,
                   const std::vector<hanabi::views::SavedView>& v) {
            catalog = c; hooks = h; shelves = v; valid = true;
        }
    };
    SavedCacheKey savedMenuKey_;
    std::unordered_map<std::string, int> savedMenuCounts_;
    struct SavedSectionAnswer {
        std::string id;
        std::vector<const api::SessionSummary*> rows;
        int unread = 0;
    };
    SavedCacheKey savedSectionKey_;
    std::vector<SavedSectionAnswer> savedSections_;
    mutable std::uint64_t viewCountsRevision_ = 0;
    mutable std::set<std::string> viewCountsSnoozed_;
    mutable model::VisibilityRules viewCountsRules_;
    mutable ViewCounts viewCounts_;
    mutable bool viewCountsValid_ = false;
    // One scroll entity serves every panel, saved view and the sub-agent
    // list, so the memory keys the offset by which list is showing --
    // the same rule the digest screens needed before panels replaced them.
    hanabi::ui::ScrollMemory listScroll_;
    static int list_scroll_key(const AppComponent& app) {
        std::string key = app.subagentSidebarOpen
                              ? "subagents"
                              : !app.savedViewId.empty() ? "view:" + app.savedViewId
                                                         : "panel:" + app.sidebarPanel;
        std::size_t h = std::hash<std::string>{}(key);
        return static_cast<int>(h & 0x3fffffffU);
    }
    // The folded rail (kt-9vy8): its dots, scroll, hover card, and the
    // card's last-sent line.
    std::vector<std::string> railSessions_;
    std::uint64_t railRevision_ = 0;
    bool railShowAuto_ = false;
    rail::Scroll railScroll_;
    RectangleType railViewRect_{};
    rail::Hover railHover_;
    double railClock_ = 0.0;
    bool focusSearchNext_ = false;
    std::string searchQueryWas_;
    int sectionTotalBefore_ = -1;
    std::optional<hanabi::search::Snippet> snippet_;
    enum class PeekState { Loading, Found, None };
    std::string railPeekId_;
    std::int64_t railPeekStamp_ = 0;
    PeekState railPeekState_ = PeekState::Loading;
    std::string railPeekText_;
    bool railPeekWanted_ = false;
    std::future<std::optional<api::Session>> railPeekFuture_;
    std::string railPeekFutureId_;
    std::uint64_t railPeekEpoch_ = 0;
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
    float listContentY_ = 0.0f;
    int listRowIndex_ = 0;
    bool auditFirstSet_ = false;
    std::unordered_map<std::string, int> sectionPages_;

    // The locked panels, in the store's order. A panel click carves the
    // list below it and leaves the main pane where it was, except the rows
    // that are boards: Settings and Spaces open a tab, and Spaces draws
    // only while the Spaces list actually holds one.
    void render_smart_views(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, bool folded, float panelW) {
        rebuild_parent_index(app);
        const auto snoozed = parked_snoozes(app);
        const ViewCounts counts = view_counts(app, snoozed);
        auto container = div(ctx, mk(parent, 3),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(folded ? 8.0f : kSbViewsTopPad)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("smart_views"));
        int idx = 1;
        for (const auto& v : Settings::get().saved_views().shelves()) {
            if (!v.builtIn || !panel_draws(app, v.id)) continue;
            const int count = v.id == "home" ? counts.home
                              : v.id == "blocked" ? counts.blocked
                              : v.id == "review"  ? counts.review
                                                  : -1;
            panel_item(ctx, container.ent(), idx++, v, count, app, folded, panelW);
        }
        if (!folded) render_hidden_line(ctx, container.ent(), app, panelW);
    }

    void panel_item(UIContext<InputAction>& ctx, Entity& parent, int idx,
                    const hanabi::views::SavedView& v, int count,
                    AppComponent& app, bool folded, float panelW) {
        // A board row never lights: it left the sidebar selection alone
        // when it opened, and two lit rows would say the reader is in two
        // places. The tab is where the board says it's showing.
        const bool active = v.id == "settings"
                                ? app.showSettings
                                : v.id != "spaces" && !app.showSettings &&
                                      app.savedViewId.empty() &&
                                      app.sidebarPanel == v.id &&
                                      !app.subagentSidebarOpen;
        const theme::Color selectedFill = theme::selected_wash();
        // What a crescent glyph cuts against, which has to be flat.
        const theme::Color ground = active
            ? theme::selected_on(theme::chrome::sidebar())
            : theme::chrome::sidebar();
        auto row = div(ctx, mk(parent, 100 + idx),
            ComponentConfig{}
                // 8 outside the wash and 9 inside it, so the selected wash
                // ends exactly where the search field ends.
                .with_size(ComponentSize{pixels(folded ? 28.0f : panelW - 16.0f),
                                         pixels(29.0f)})
                .with_margin(Margin{.right = pixels(folded ? 3.0f : 8.0f),
                                    .bottom = pixels(2),
                                    .left = pixels(folded ? 3.0f : 8.0f)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(7),
                                      .right = pixels(folded ? 0.0f : 8.0f),
                                      .bottom = pixels(7),
                                      .left = pixels(folded ? 5.0f : 9.0f)})
                .with_custom_background(active ? selectedFill : theme::Color{0, 0, 0, 0})
                .with_custom_hover_bg(active ? selectedFill
                                             : theme::row_hover_wash())
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_corner_radius(6.0f)
                .with_debug_name("smart_item"));
        hanabi::a11y::set_name(
            row.ent(), v.name + (count > 0 ? " (" + std::to_string(count) + ")" : "") +
                           (active ? ", selected" : ""),
            hanabi::a11y::Role::Tab);
        if (active)
            div(ctx, mk(row.ent(), 9),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(0), pixels(0)})
                    .with_transparent_bg()
                    .with_debug_name(v.id == "settings" ? "sb_settings_selected"
                                                        : "sb_panel_selected_" + v.id));
        row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (pointer_click(ctx, row.ent())) select_panel(app, v.id);
        if (right_pressed_in(ctx, app, row.ent()))
            app.open_view_menu(v.id, ctx.mouse.pos.x, ctx.mouse.pos.y);

        const theme::Color ink = active ? theme::text_primary() : theme::text_secondary();
        const std::string glyph = panel_glyph(v.id);
        // The shelf faces, reconnected: draw_shelf_face had no caller after
        // the panel rows were rebuilt, whatever the gaps file records.
        // Home and Pinned blink calmly; Archived and Settings keep their
        // marks, because no face says those.
        hanabi::mm3::Face face{};
        const bool wears_face = hanabi::status_mark::mm3_on() &&
                                hanabi::mm3::shelf_face(glyph.c_str(), &face);
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(18), pixels(18)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([glyph, ink, ground, wears_face, face](RectangleType rect) {
                    if (wears_face)
                        hanabi::status_mark::draw_shelf_face(
                            face, rect.x + rect.width * 0.5f,
                            rect.y + rect.height * 0.5f,
                            hanabi::viewport::px(10.0f), ink);
                    else
                        draw_sidebar_glyph(glyph, rect, ink, ground, 15.0f);
                })
                .with_debug_name(wears_face ? "sv_icon_mm3_" + v.id
                                            : std::string("sv_icon")));
        if (folded) {
            // The attention pill hangs at the row's top trailing corner,
            // which is why folded content isn't clipped to the card. It's
            // the expanded row's pill at the expanded row's size: the corner
            // offset keeps its trailing edge eight points past the row, so
            // a three-digit count grows left over the icon rather than off
            // the rail's edge, and the 29pt row still shows the glyph under
            // a 17pt pill.
            if (count > 0) {
                const std::string text = std::to_string(count);
                const float w = badge_width(text);
                div(ctx, mk(row.ent(), 3),
                    ComponentConfig{}
                        .with_label(text)
                        .with_size(ComponentSize{pixels(w), pixels(kBadgeD)})
                        .with_absolute_position(pixels(28.0f - w + 8.0f), pixels(-1.0f))
                        .with_custom_background(theme::attention_badge())
                        .with_custom_text_color(theme::on_fill(theme::attention_badge()))
                        .with_font("mono", badge_font_px())
                        .with_font_weight(theme::type::EMPHASIS)
                        .with_alignment(TextAlignment::Center)
                        .with_roundness(1.0f)
                        .with_render_layer(3)
                        .with_debug_name("sv_count"));
            }
            return;
        }
        spacer_x(ctx, row.ent(), 7, kViewLabelGap);
        const std::string countText = std::to_string(count);
        const float badgeW = badge_width(countText);
        const bool showCount = count > 0;
        const float labelW = std::max(
            16.0f, panelW - 16.0f - 9.0f - 18.0f - kViewLabelGap - 8.0f -
                       (showCount ? badgeW : 0.0f));
        {
            ComponentConfig cfg = ComponentConfig{}
                .with_label(v.name)
                .with_size(ComponentSize{pixels(labelW), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(view_label_px())
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("sv_label");
            if (active) cfg.with_font_weight(theme::type::EMPHASIS);
            div(ctx, mk(row.ent(), 2), cfg);
        }
        if (showCount) {
            const theme::Color badge = theme::attention_badge();
            div(ctx, mk(row.ent(), 3),
                ComponentConfig{}
                    .with_label(countText)
                    .with_size(ComponentSize{pixels(badgeW), pixels(kBadgeD)})
                    .with_custom_background(badge)
                    .with_custom_text_color(theme::on_fill(badge))
                    .with_font("mono", badge_font_px())
                    .with_font_weight(theme::type::EMPHASIS)
                    .with_alignment(TextAlignment::Center)
                    .with_roundness(1.0f)
                    .with_debug_name("sv_count"));
        }
    }

    // "N hidden" with Manage, whenever a non-custom panel isn't on screen.
    void render_hidden_line(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float panelW) {
        const auto hidden = Settings::get().saved_views().hidden_panels();
        if (hidden.empty()) return;
        auto row = div(ctx, mk(parent, 190),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(panelW), pixels(kSbHiddenH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(8), .left = pixels(17)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sb_hidden_line"));
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(18), pixels(18)})
                .with_transparent_bg()
                .with_on_draw_fg([](RectangleType rect) {
                    draw_sidebar_glyph("eye_slash", rect, theme::text_secondary(),
                                       theme::chrome::sidebar(), 13.0f);
                })
                .with_debug_name("sb_hidden_icon"));
        spacer_x(ctx, row.ent(), 7, 10.0f);
        const std::string manage = "Manage\xe2\x80\xa6";
        const float manageW = 58.0f;
        {
            const std::string count = std::to_string(hidden.size());
            auto hiddenCount = div(ctx, mk(row.ent(), 2),
                count_row(std::max(30.0f, panelW - 17.0f - 18.0f - 10.0f - manageW - 8.0f),
                          18.0f)
                    .with_debug_name("sb_hidden_count"));
            hanabi::a11y::set_name(hiddenCount.ent(), count + " hidden",
                                   hanabi::a11y::Role::None);
            numeric_text::render(ctx, hiddenCount.ent(), count + " hidden",
                                 18.0f, theme::text_secondary(),
                                 theme::type::CHROME_BODY_PT);
        }
        auto btn = button(ctx, mk(row.ent(), 3),
            ComponentConfig{}
                .with_label(manage)
                .with_size(ComponentSize{pixels(manageW), pixels(24)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Left)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_debug_name("sb_manage"));
        if (btn) {
            const auto rc = btn.ent().get<afterhours::ui::UIComponent>().rect();
            app.open_view_menu(kManageMenuId, rc.x, rc.y + rc.height + 2.0f);
        }
    }

    std::vector<std::pair<std::string, std::string>> multiplex_groups(
        const AppComponent& app) const {
        std::vector<std::pair<std::string, std::string>> out;
        const auto* window = app.layoutDocument.live_window();
        if (window == nullptr) return out;
        for (const auto* node :
             model::layout_nodes_of(window->root, model::LayoutNode::Kind::Group))
            out.emplace_back(node->id,
                             node->name.empty() ? "Multiplex view" : node->name);
        return out;
    }

    float multiplex_height(const AppComponent& app) const {
        const std::size_t n = multiplex_groups(app).size();
        if (n == 0) return 0.0f;
        // A header and its rows, scrolling in its own bounded scroller past
        // eight rows and capped at 224.
        return kSbSectionH + std::min(224.0f, static_cast<float>(n) * kRowHeight) + 4.0f;
    }

    void render_multiplexes(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float panelW) {
        const auto groups = multiplex_groups(app);
        if (groups.empty()) return;
        auto head = div(ctx, mk(parent, 201),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kSbSectionH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(8)})
                .with_custom_background(theme::wash(theme::roles().tab_ink, 0.05))
                .with_roundness(0.0f)
                .with_debug_name("folder_head_Multiplexes"));
        div(ctx, mk(head.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(16), pixels(18)})
                .with_transparent_bg()
                .with_on_draw_fg([](RectangleType rect) {
                    draw_chevron(rect, false, theme::text_secondary());
                })
                .with_debug_name("folder_chevron"));
        {
            const std::string count = std::to_string(groups.size());
            auto title = div(ctx, mk(head.ent(), 2),
                count_row(std::max(16.0f, panelW - 32.0f), 18.0f)
                    .with_margin(Margin{.left = pixels(6)})
                    .with_debug_name("folder_name"));
            hanabi::a11y::set_name(title.ent(), "MULTIPLEXES (" + count + ")",
                                   hanabi::a11y::Role::Heading);
            render_section_title(ctx, title.ent(), "MULTIPLEXES",
                                 " (" + count + ")",
                                 std::max(16.0f, panelW - 32.0f), 18.0f,
                                 theme::text_secondary());
        }
        const float h = std::min(224.0f, static_cast<float>(groups.size()) * kRowHeight);
        auto scroll = div(ctx, mk(parent, 202),
            preset::ScrollPanel()
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_debug_name("sb_multiplex_scroll"));
        hanabi::apply_scroll_prefs(scroll.ent());
        if (scroll.ent().has<afterhours::ui::HasScrollView>())
            scroll.ent().get<afterhours::ui::HasScrollView>().show_scrollbar =
                groups.size() > 8;
        int i = 0;
        for (const auto& [id, name] : groups) {
            auto row = div(ctx, mk(scroll.ent(), 210 + i++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(panelW - 8.0f), pixels(kRowHeight)})
                    .with_margin(Margin{.left = pixels(4), .right = pixels(4)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_padding(Padding{.left = pixels(8), .right = pixels(8)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::row_hover_wash())
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_corner_radius(6.0f)
                    .with_debug_name("sb_multiplex_" + id));
            row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            if (pointer_click(ctx, row.ent())) {
                app.requestOpenTab = std::string(model::kGroupTabPrefix) + id;
                app.requestOpenTabPane = app.focusedPane;
                app.requestOpenTabKeep = false;
            }
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(16), pixels(18)})
                    .with_transparent_bg()
                    .with_on_draw_fg([](RectangleType rect) {
                        draw_sidebar_glyph("multiplex", rect, theme::text_secondary(),
                                           theme::chrome::sidebar(), 13.0f);
                    })
                    .with_debug_name("sb_multiplex_icon"));
            div(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_label(name)
                    .with_size(ComponentSize{pixels(panelW - 48.0f), pixels(18)})
                    .with_margin(Margin{.left = pixels(6)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("sb_multiplex_name"));
        }
        spacer(ctx, parent, 203, 4.0f);
    }

    // Saved views and the one Filter button, on their own row: a plate of
    // muted text at 10% with a hairline, 28 tall, 6 between them.
    void render_saved_views_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, float panelW) {
        const int filters = filter_count(app);
        const float filterW = filters == 0 ? 32.0f : filters < 10 ? 52.0f : 60.0f;
        auto row = div(ctx, mk(parent, 220),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kSbSavedH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(5), .right = pixels(8),
                                      .bottom = pixels(5), .left = pixels(8)})
                .with_transparent_bg()
                .with_debug_name("sb_saved_row"));
        const theme::Color plate =
            theme::wash(theme::resolved().text_secondary, 0.10);
        const float dropW = std::max(64.0f, panelW - 16.0f - 6.0f - filterW);
        const auto* lit = app.savedViewId.empty()
                              ? nullptr
                              : Settings::get().saved_views().find(app.savedViewId);
        auto drop = div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(dropW), pixels(28)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(8), .right = pixels(6)})
                .with_custom_background(plate)
                .with_custom_hover_bg(theme::wash(theme::roles().tab_ink, 0.18))
                .with_border(theme::hairline_on(theme::chrome::sidebar()), pixels(1.0f))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_corner_radius(8.0f)
                .with_debug_name("sb_saved_views"));
        hanabi::a11y::set_name(drop.ent(), "Saved views");
        drop.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (pointer_click(ctx, drop.ent())) {
            const auto rc = drop.ent().get<afterhours::ui::UIComponent>().rect();
            app.open_view_menu(kSavedMenuId, rc.x, rc.y + rc.height + 2.0f);
        }
        div(ctx, mk(drop.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(16), pixels(18)})
                .with_transparent_bg()
                .with_on_draw_fg([plate](RectangleType rect) {
                    draw_sidebar_glyph("bookmark", rect, theme::attention_badge(), plate, 13.0f);
                })
                .with_debug_name("sb_saved_icon"));
        {
            ComponentConfig cfg = ComponentConfig{}
                .with_label(lit != nullptr ? lit->name : "Saved views")
                .with_size(ComponentSize{pixels(dropW - 16.0f - 18.0f - 14.0f), pixels(18)})
                .with_margin(Margin{.left = pixels(4)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("sb_saved_label");
            if (lit != nullptr) cfg.with_font_weight(theme::type::EMPHASIS);
            div(ctx, mk(drop.ent(), 2), cfg);
        }
        div(ctx, mk(drop.ent(), 3),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(14), pixels(18)})
                .with_transparent_bg()
                .with_on_draw_fg([plate](RectangleType rect) {
                    draw_sidebar_glyph("chevrons_updown", rect, theme::text_secondary(), plate, 12.0f);
                })
                .with_debug_name("sb_saved_chevrons"));
        spacer_x(ctx, row.ent(), 7, 6.0f);
        auto filt = div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(filterW), pixels(28)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_custom_background(plate)
                .with_custom_hover_bg(theme::wash(theme::roles().tab_ink, 0.18))
                .with_border(theme::hairline_on(theme::chrome::sidebar()), pixels(1.0f))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_corner_radius(8.0f)
                .with_debug_name("sb_search_filter"));
        hanabi::a11y::set_name(filt.ent(), "Filter");
        filt.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (pointer_click(ctx, filt.ent())) {
            const auto rc = filt.ent().get<afterhours::ui::UIComponent>().rect();
            app.open_view_menu(kListMenuId, rc.x, rc.y + rc.height + 2.0f);
        }
        div(ctx, mk(filt.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(20), pixels(28)})
                .with_transparent_bg()
                .with_on_draw_fg([](RectangleType rc) {
                    hanabi::icons::draw_at("sliders", rc.x + rc.width * 0.5f,
                                           rc.y + rc.height * 0.5f, 14.0f,
                                           theme::text_secondary());
                })
                .with_debug_name("sb_filter_icon"));
        if (filters > 0) {
            const std::string text = std::to_string(filters);
            // The pill prices its own digits. The sheet doesn't state this
            // count's size, so it stays at the caption it drew at; only the
            // face changes, and a mono pair is wider than the fixed 22 the
            // pill used to assume. The button around it keeps the widths
            // the sheet does state (32/52/60).
            const float pillW =
                std::max(16.0f, std::ceil(theme::text_px_mono(
                                    text,
                                    theme::type::mono_chrome_points(
                                        theme::type::CAPTION_PT),
                                    theme::type::EMPHASIS)) +
                                    8.0f);
            div(ctx, mk(filt.ent(), 2),
                ComponentConfig{}
                    .with_label(text)
                    .with_size(ComponentSize{pixels(pillW), pixels(16)})
                    .with_custom_background(theme::accent_fill())
                    .with_custom_text_color(theme::on_fill(theme::accent_fill()))
                    .with_font("mono", theme::type::mono_chrome_points(
                                           theme::type::CAPTION_PT))
                    .with_font_weight(theme::type::EMPHASIS)
                    .with_alignment(TextAlignment::Center)
                    .with_roundness(1.0f)
                    .with_debug_name("sb_filter_count"));
        }
    }

    // Distinct filters in force: typed tokens, a last-active choice, a lit
    // view's attention, and only-ungrouped. Grouping and sorting don't
    // count, because they aren't filters.
    static int filter_count(const AppComponent& app) {
        int n = hanabi::sidebar_query::parse(
                    app.searchQuery,
                    static_cast<std::int64_t>(std::time(nullptr)),
                    hanabi::sidebar_query::Availability::in_this_client())
                    .filter_count();
        if (Settings::get().get_only_ungrouped()) ++n;
        if (!app.savedViewId.empty())
            if (const auto* v = Settings::get().saved_views().find(app.savedViewId);
                v != nullptr) {
                if (v->attention != hanabi::views::Attention::Any) ++n;
                n += hanabi::sidebar_query::parse(
                         v->query, static_cast<std::int64_t>(std::time(nullptr)),
                         hanabi::sidebar_query::Availability::in_this_client())
                         .filter_count();
            }
        return n;
    }

    float failure_height(const AppComponent& app) const {
        return app.listError.empty() ? 0.0f : 64.0f;
    }

    // A catalog failure is a danger banner card with Retry at the right,
    // not red words with no card and no way to act on them.
    void render_catalog_failure(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, float panelW) {
        if (app.listError.empty()) return;
        spacer(ctx, parent, 229, 12.0f);
        auto card = div(ctx, mk(parent, 230),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(52.0f)})
                .with_margin(Margin{.left = pixels(8), .right = pixels(8)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(10), .right = pixels(8)})
                .with_custom_background(theme::over_opacity(
                    theme::declared().danger, theme::chrome::sidebar(), 0.16))
                .with_border(theme::over_opacity(theme::declared().danger,
                                                 theme::chrome::sidebar(), 0.40),
                             pixels(1.0f))
                .with_corner_radius(12.0f)
                .with_debug_name("sb_catalog_failure"));
        div(ctx, mk(card.ent(), 1),
            ComponentConfig{}
                .with_label("Couldn't load your conversations")
                .with_size(ComponentSize{pixels(panelW - 16.0f - 70.0f), pixels(36)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("sb_catalog_failure_text"));
        auto retry = button(ctx, mk(card.ent(), 2),
            ComponentConfig{}
                .with_label("Retry")
                .with_size(ComponentSize{pixels(52), pixels(24)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::CHROME_BODY)
                // A banner action, not a design button: body semibold.
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_debug_name("sb_catalog_retry"));
        if (retry) app.requestListRefresh = true;
    }

    static int panel_count(const AppComponent& app) {
        int panels = 0;
        for (const auto& v : Settings::get().saved_views().shelves())
            if (v.builtIn && panel_draws(app, v.id)) ++panels;
        return panels;
    }

    // The fixed column above the list, measured from what's really there.
    float measure_column(const AppComponent& app, bool settingsMode) {
        const int panels = panel_count(app);
        const bool searching =
            !settingsMode &&
            app.searchQuery.find_first_not_of(" \t") != std::string::npos;
        float h = kSbTitlebarH + kSbSearchH;
        if (!searching) {
            h += kSbViewsTopPad + static_cast<float>(panels) * kSbViewRowH;
            if (!Settings::get().saved_views().hidden_panels().empty()) h += kSbHiddenH;
        }
        if (settingsMode) return h + kSbListGap;
        h += (searching ? 0.0f : multiplex_height(app)) + kSbSavedH +
             failure_height(app) + kSbListGap;
        return h;
    }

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
    std::string group_key_for(const api::SessionSummary& s) {
        for (const auto& section : buckets_.sections())
            for (const auto* m : section.members)
                if (m->id == s.id) return section.key;
        return "recent";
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

    // `rowsTop` is where this section's rows start in the scroll content.
    // Sections used to each window against the raw scroll offset as if they
    // started the list, which worked only while caps kept one section on
    // screen; uncapped Pinned, Needs you, Recents and Archived need the
    // cumulative offset or every section builds the same screenful.
    RowWindow row_window(Entity& parent, int limit, bool uniformHeight,
                         float rowsTop = 0.0f) const {
        RowWindow w;
        w.last = limit;
        if (!parent.has<afterhours::ui::HasScrollView>()) return w;
        const auto& sv = parent.get<afterhours::ui::HasScrollView>();
        const float viewH = sv.viewport_or_zero().y;
        if (viewH <= 0.0f) {
            // Frame one has no viewport yet. A bounded first screenful is
            // enough; building the lot is what a 2,000-child parent punishes.
            w.last = std::min(limit, 60);
            w.below = static_cast<float>(limit - w.last) * kRowHeight;
            return w;
        }
        const float pending =
            std::fabs(sv.scroll_target.y - sv.scroll_offset.y);
        const int overscan =
            kOverscanRows +
            std::min(kFlingOverscanRows,
                     static_cast<int>(pending / kRowHeight) + 1) +
            (uniformHeight ? 0 : 6);
        const float top = sv.scroll_offset.y - rowsTop;
        int first = static_cast<int>(std::floor(top / kRowHeight)) - overscan;
        int span = static_cast<int>(viewH / kRowHeight) + 2 + 2 * overscan;
        if (span > kMaxWindowRows) span = kMaxWindowRows;
        int last = first + span;
        first = std::clamp(first, 0, limit);
        last = std::clamp(last, first, limit);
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

    // The resize handle inside the card's trailing edge: 5 of hit width, a
    // 1pt line while it's held or focused, arrows moving it 16 (64 with
    // Shift), and Home returning to 280. The width is the reader's, clamped
    // by the layout, and it persists in the layout document.
    bool resizeArmed_ = false;
    void render_resize_handle(UIContext<InputAction>& ctx, Entity& uiRoot,
                              LayoutComponent& layout, AppComponent& app) {
        const auto& r = layout.sidebar;
        const float x = r.x + r.width - 5.0f;
        auto handle = button(ctx, mk(uiRoot, 995),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(5), pixels(r.height)})
                .with_absolute_position()
                .with_translate(x, r.y)
                .with_transparent_bg()
                .with_cursor(afterhours::ui::CursorType::ResizeH)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.0f)
                .with_render_layer(9)
                .with_on_draw_fg([this](RectangleType rc) {
                    if (!resizeArmed_) return;
                    afterhours::draw_rectangle(
                        RectangleType{rc.x + 2.0f, rc.y, 1.0f, rc.height},
                        theme::accent());
                })
                .with_debug_name("sb_resize"));
        hanabi::a11y::set_name(handle.ent(), "Sidebar width");
        const bool on = ctx.mouse.pos.x >= x && ctx.mouse.pos.x <= x + 5.0f &&
                        ctx.mouse.pos.y >= r.y && ctx.mouse.pos.y <= r.y + r.height;
        if (ctx.mouse.just_pressed) resizeArmed_ = on;
        if (!ctx.mouse.left_down) resizeArmed_ = false;
        const auto set_width = [&](float wanted) {
            layout.sidebarWidth = std::clamp(wanted, 200.0f, 560.0f);
            const float target = LayoutSystem::expanded_sidebar_width(
                hanabi::viewport::width(), layout.sidebarWidth, app.groupCount);
            layout.sidebarAnimWidth = layout.sidebarAnimTarget = layout.sidebarAnimFrom = target;
            layout.sidebarAnimT = 1.0f;
            app.layoutDocument.sidebar.width = layout.sidebarWidth;
        };
        if (resizeArmed_ && ctx.mouse.left_down) set_width(ctx.mouse.pos.x - r.x);
        if (ctx.has_focus(handle.ent().id)) {
            const float step = hanabi::keys::shift_down() ? 64.0f : 16.0f;
            if (hanabi::keys::pressed(hanabi::keys::kLeft)) set_width(layout.sidebarWidth - step);
            if (hanabi::keys::pressed(hanabi::keys::kRight)) set_width(layout.sidebarWidth + step);
            if (hanabi::keys::pressed(hanabi::keys::kHome)) set_width(280.0f);
        }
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
                      bool headerless = false, int cap = kBucketCap,
                      const model::ListSection* section = nullptr) {
        (void)catchAll;
        std::vector<const api::SessionSummary*>& members = members_;
        members.assign(collected.begin(), collected.end());
        sectionTotalBefore_ = section != nullptr ? section->totalBeforeQuery : -1;
        const model::FolderState folderState = model::folder_state(
            members, 0, model::catalog_read(app.liveListSeen, app.listError));
        const int total = static_cast<int>(members.size());
        rowsMatched_ += total;
        if (members.empty()) {
            if (!headerless) {
                const bool collapsed = render_group_header(
                    ctx, parent, base, name, key, folderState,
                    theme::text_secondary(), app, q, panelW);
                listContentY_ += kSbSectionH;
                if (!collapsed && section != nullptr && !section->emptyNote.empty()) {
                    div(ctx, mk(parent, base + 195),
                        ComponentConfig{}
                            .with_label(section->emptyNote)
                            .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(36)})
                            .with_margin(Margin{.left = pixels(8), .top = pixels(0)})
                                                        .with_transparent_bg()
                            .with_custom_text_color(theme::text_secondary())
                            .with_font_size(theme::type::CHROME_BODY)
                            .with_alignment(TextAlignment::Left)
                            // Wrap, don't ellipsize: the box already reserves
                            // two lines, and "Archive a thread from i..."
                            // was the differential harness's step 03.
                            .with_text_overflow(TextOverflow::Wrap)
                            .with_debug_name("sb_empty_note"));
                    listContentY_ += 36.0f;
                }
            }
            return 0;
        }
        // Archived pages fifty at a time; ordinary sections are whole.
        int limit = total;
        if (cap < total) {
            const int pages = std::max(1, sectionPages_[key]);
            limit = std::min(total, cap * pages);
        }
        // The carve already ordered the section. A hand-arranged prefix
        // still wins inside it, and nothing re-sorts (or holds rows
        // against activity) here.
        if (q.empty())
            if (auto it = app.rowOrder.find(key); it != app.rowOrder.end())
                model::apply_row_order(members, it->second);
        const VisibleKey vk{key, buckets_.rebuilds(), app.subagentCatalogRevision,
                            app.expandedRevision, app.rowOrderRevision, limit,
                            total, q, 0, Settings::get().get_sort_order(),
                            app.createdAtRevision};
        VisibleCache& vc = visibleByFolder_[key];
        if (!(vk == vc.key)) {
            // A child already drawn as a hit is not repeated under its
            // parent, and unfiltered children never ride a search.
            model::flatten_visible(members, limit, childIndex_,
                                   q.empty() ? app.expandedParents
                                             : std::vector<std::string>{},
                                   vc.rows);
            vc.key = vk;
        }
        visible_ = &vc.rows;
        const float rowsTop = listContentY_ + (headerless ? 0.0f : kSbSectionH);
        return render_group(ctx, parent, base, name, key, members, app, q,
                            panelW, archivedStyle, headerless, cap, limit,
                            row_window(parent, static_cast<int>(vc.rows.size()),
                                       q.empty(), rowsTop),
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
        // A live search draws sections unfolded without touching the
        // stored fold.
        if (!q.empty()) collapsed = false;
        // One row by the same template as a thread row, on a 5% band. The
        // count sits beside the name the way the reference spells it --
        // "NEEDS YOU (2)" -- rather than in a right-aligned column with a
        // second, competing claim about what needs you.
        const theme::Color band = theme::wash(theme::roles().tab_ink, 0.05);
        auto head = div(ctx, mk(parent, base),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kSbSectionH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(8), .left = pixels(8)})
                .with_custom_background(band)
                .with_custom_hover_bg(theme::wash(theme::roles().tab_ink, 0.13))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_roundness(0.0f)
                .with_debug_name("folder_head_" + name));
        head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (model::is_space_section(key) && right_pressed_in(ctx, app, head.ent()))
            app.open_view_menu(std::string(kSpaceMenuPrefix) + key.substr(6), ctx.mouse.pos.x,
                               ctx.mouse.pos.y);
        if (model::is_web_folder_section(key) && right_pressed_in(ctx, app, head.ent()))
            app.open_view_menu(std::string(kFolderMenuPrefix) + key.substr(7), ctx.mouse.pos.x,
                               ctx.mouse.pos.y);
        if (q.empty() && head.ent().get<afterhours::ui::HasClickListener>().down) {
            if (app.collapsedFolders.count(key))
                app.collapsedFolders.erase(key);
            else
                app.collapsedFolders.insert(key);
            app.foldAllFolders = false;
            Settings::get().set_collapsed_sections(std::vector<std::string>(
                app.collapsedFolders.begin(), app.collapsedFolders.end()));
            collapsed = app.collapsedFolders.count(key) > 0;
        }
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
        float used = 16.0f + 6.0f;
        if (model::is_web_folder_section(key)) {
            // One of eight colours by the folder id's FNV-1a hash, so a
            // folder keeps its colour without anyone choosing one.
            std::uint32_t hash = 2166136261u;
            for (unsigned char c : key.substr(7)) {
                hash ^= c;
                hash *= 16777619u;
            }
            static constexpr theme::Color kSwatches[8] = {
                {105, 184, 230, 255}, {185, 154, 235, 255}, {63, 191, 127, 255},
                {252, 108, 5, 255},   {241, 78, 83, 255},   {240, 201, 90, 255},
                {90, 200, 200, 255},  {230, 130, 180, 255}};
            const theme::Color swatch = kSwatches[hash % 8];
            div(ctx, mk(head.ent(), 3),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(8), pixels(8)})
                    .with_margin(Margin{.left = pixels(6)})
                    .with_custom_background(swatch)
                    .with_corner_radius(2.0f)
                    .with_debug_name("folder_swatch"));
            used += 14.0f;
        }
        const std::string title = fmtutil::to_upper(name);
        const std::string total = std::to_string(folderState.total);
        const std::string before = sectionTotalBefore_ >= 0
                                       ? std::to_string(sectionTotalBefore_)
                                       : std::string();
        const float titleW = std::max(16.0f, panelW - 16.0f - used);
        auto titleRow = div(ctx, mk(head.ent(), 4),
            count_row(titleW, 18.0f)
                .with_margin(Margin{.left = pixels(6)})
                .with_debug_name("folder_name"));
        hanabi::a11y::set_name(
            titleRow.ent(),
            title + " (" + total + (before.empty() ? "" : " of " + before) + ")",
            hanabi::a11y::Role::Heading);
        render_section_title(
            ctx, titleRow.ent(), title,
            " (" + total + (before.empty() ? "" : " of " + before) + ")",
            titleW, 18.0f, headColor);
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
                     bool archived, bool headerless, int, int limit,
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
            listContentY_ += kSbSectionH;
            if (collapsed) {
                listRowIndex_ += static_cast<int>(visible_->size());
                return static_cast<int>(members.size());
            }
        }

        const int total = static_cast<int>(members.size());
        rowsRendered_ += win.last - win.first;
        if (win.last > win.first && !auditFirstSet_) {
            rowsFirst_ = listRowIndex_ + win.first;
            auditFirstSet_ = true;
        }
        const int sectionRows = static_cast<int>(visible_->size());
        listContentY_ += static_cast<float>(sectionRows) * kRowHeight;
        listRowIndex_ += sectionRows;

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

                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_debug_name("child_row_wrap"));
                const afterhours::EntityID childEnt = render_chat_row(
                    ctx, wrap.ent(), 1, *s, app, archived, panelW, key);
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
                                         panelW, key);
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
        if (limit < total) {
            const int hidden = total - limit;
            listContentY_ += kRowHeight;
            const std::string hiddenText = std::to_string(hidden);
            auto more = div(ctx, mk(parent, base + kMoreRowIdOffset),
                ComponentConfig{}
                    .with_size(ComponentSize{
                        percent(1.0f),
                        pixels(kRowHeight)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    // Align the "Show N more" label with the thread-row
                    // TITLE text above it, not the row's left edge. A thread
                    // row's title begins after the row left inset (22px) PLUS
                    // its leading status-glyph slot (kGlyphW = 12px), so its
                    // text starts at 34px. The old 22px here left the label
                    // flush under the glyph column instead of under the titles;
                    // matching 22 + kGlyphW lands "Show N more…" directly under
                    // the thread titles so it reads as part of the same list.
                    // The label this replaces drew five points in from its
                    // own box, whatever its padding said, so the runs keep
                    // that inset on top of the alignment above.
                    .with_padding(Padding{.top = pixels(2), .right = pixels(8),
                                          .bottom = pixels(2),
                                          .left = pixels(kRowLeftInset + kGlyphW +
                                                         kRowTitlePad +
                                                         kAhTextInset)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::row_hover_wash())
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_roundness(0.3f)
                    .with_debug_name("sb_show_more"));
            hanabi::a11y::set_name(more.ent(), "Show " + hiddenText + " more");
            numeric_text::render(ctx, more.ent(),
                                 "Show " + hiddenText + " more",
                                 kRowHeight - 4.0f, theme::text_faint(),
                                 theme::type::CHROME_BODY_PT);
            more.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            if (more.ent().get<afterhours::ui::HasClickListener>().down)
                sectionPages_[key] = std::max(1, sectionPages_[key]) + 1;
        }
        return total;
    }



    // ---- search notes, settings hits, suggestions ------------------------
    // The lines above the results: what was ignored, how much of the
    // history was actually read, and how many matched. A count without
    // its coverage is the failure the index exists to avoid.
    void render_search_notes(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app, float panelW) {
        const auto& parsed = buckets_.parsed_query();
        int at = 910;
        const auto line = [&](const std::string& text, theme::Color ink,
                              const char* dbg) {
            if (text.empty()) return;
            div(ctx, mk(parent, at++),
                ComponentConfig{}
                    .with_label(text)
                    .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(28)})
                    .with_margin(Margin{.left = pixels(8)})
                    .with_transparent_bg()
                    .with_custom_text_color(ink)
                    .with_font_size(theme::type::CAPTION)
                    .with_alignment(TextAlignment::Left)
                    // The coverage note exists to admit what wasn't read;
                    // ellipsizing it to "...conversations - othe..." threw
                    // away exactly that admission (differential step 05).
                    .with_text_overflow(TextOverflow::Wrap)
                    .with_roundness(0.0f)
                    .with_debug_name(dbg));
            listContentY_ += 28.0f;
        };
        line(parsed.ignored_line(), theme::attention_badge(), "sb_search_ignored");
        line(!app.searchIndexingLine.empty()
                 ? app.searchIndexingLine
                 : app.searchIndex.coverage_line(app.sessions.size()),
             theme::text_faint(), "sb_search_coverage");
        if (!buckets_.sections().empty() || !app.searchDrawnIds.empty()) {
            // The match count is a tally, so its digits take the code face.
            // The coverage and ignored lines above stay as they are: they're
            // sentences that wrap, built somewhere else, and splitting a
            // number out of one would stop it wrapping.
            const std::string count = std::to_string(app.searchDrawnIds.size());
            std::string words = app.searchDrawnIds.size() == 1 ? " match" : " matches";
            if (!parsed.filters.empty()) words += " \xc2\xb7 Clear filters";
            auto summary = div(ctx, mk(parent, at++),
                count_row(std::max(16.0f, panelW - 16.0f), 28.0f)
                    .with_margin(Margin{.left = pixels(8)})
                    .with_debug_name("sb_search_summary"));
            hanabi::a11y::set_name(summary.ent(), count + words,
                                   hanabi::a11y::Role::None);
            numeric_text::render(ctx, summary.ent(), count + words, 28.0f,
                                 theme::text_faint(), theme::type::CAPTION_PT);
            listContentY_ += 28.0f;
        }
    }

    // Include settings: up to five live settings under the thread results,
    // each opening its pane with the row revealed. Gaps don't draw here --
    // the reader came for a switch.
    int render_settings_matches(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, float panelW) {
        if (!Settings::get().get_search_include_settings()) return 0;
        const auto& parsed = buckets_.parsed_query();
        if (parsed.text.empty()) return 0;
        namespace cat = hanabi::settings_catalog;
        int shown = 0;
        for (const cat::Hit& hit : cat::search(parsed.text)) {
            if (hit.row == nullptr || shown >= 5) continue;
            const std::string label = std::string(hit.title()) + "  \xc2\xb7  Settings \xe2\x80\xba " +
                                      cat::pane_info(hit.pane()).label;
            auto row = button(
                ctx, mk(parent, 920 + shown),
                ComponentConfig{}
                    .with_label(label)
                    .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(28)})
                    .with_margin(Margin{.left = pixels(8)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::row_hover_wash())
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_debug_name("sb_settings_match_" + std::to_string(shown)));
            listContentY_ += 28.0f;
            if (row) {
                app.settingsPane = cat::pane_info(hit.pane()).slug;
                Settings::get().set_settings_pane(app.settingsPane);
                app.settingsRevealRow = hit.id();
                app.settingsRevealFrames = 90;
                app.requestOpenTab =
                    model::surface_tab_id(model::Surface::Settings);
                app.requestOpenTabKeep = true;
            }
            ++shown;
        }
        return shown;
    }

    hanabi::search::SuggestionList current_suggestions(AppComponent& app) {
        hanabi::search::SuggestionContext ctx;
        ctx.sections = {"Pinned", "Needs you", "Recents", "Archived", "Personal"};
        for (const auto& sp : app.spaces)
            if (!sp.name.empty()) ctx.sections.push_back(sp.name);
        for (const auto& f : app.webFolders.folders) ctx.sections.push_back(f.name);
        return hanabi::search::suggestions(app.searchQuery, ctx);
    }

    // The field's keyboard, resolved where the drawn order is known.
    // Suggestions own the arrows while they are open; otherwise the id
    // cursor walks drawn results, clamped, entering at the nearest end.
    void drive_search_keyboard(UIContext<InputAction>& ctx, AppComponent& app) {
        if (!app.searchFieldFocused) return;
        const bool closed = app.searchSuggestionsClosedFor == app.searchQuery;
        const auto list = closed ? hanabi::search::SuggestionList{}
                                 : current_suggestions(app);
        if (app.escape == EscapeIntent::SidebarSearch) {
            if (!list.rows.empty()) {
                app.searchSuggestionsClosedFor = app.searchQuery;
                app.searchSuggestionIndex = -1;
            } else if (!app.searchQuery.empty()) {
                app.searchQuery.clear();
                app.searchCursorId.clear();
                // Or the empty query's suggestions reopen and eat the
                // press that was meant to blur.
                app.searchSuggestionsClosedFor = app.searchQuery;
            } else {
                // FAKE, not ROOT: ROOT lets try_to_grab hand the caret
                // straight back to this field.
                ctx.set_focus(ctx.FAKE);
                app.searchFieldFocused = false;
            }
            return;
        }
        if (app.arrow == ArrowIntent::SidebarSearch) {
            if (!list.rows.empty()) {
                const int n = static_cast<int>(list.rows.size());
                if (app.searchSuggestionIndex < 0)
                    app.searchSuggestionIndex = app.arrowDelta > 0 ? 0 : n - 1;
                else
                    app.searchSuggestionIndex = std::clamp(
                        app.searchSuggestionIndex + app.arrowDelta, 0, n - 1);
            } else if (!app.searchDrawnIds.empty()) {
                const auto it = std::find(app.searchDrawnIds.begin(),
                                          app.searchDrawnIds.end(),
                                          app.searchCursorId);
                if (it == app.searchDrawnIds.end())
                    app.searchCursorId = app.arrowDelta > 0
                                             ? app.searchDrawnIds.front()
                                             : app.searchDrawnIds.back();
                else {
                    const long at = std::clamp<long>(
                        static_cast<long>(it - app.searchDrawnIds.begin()) +
                            app.arrowDelta,
                        0, static_cast<long>(app.searchDrawnIds.size()) - 1);
                    app.searchCursorId = app.searchDrawnIds[static_cast<std::size_t>(at)];
                }
            }
            return;
        }
        const bool tab = hanabi::keys::pressed(hanabi::keys::kTab);
        const bool enter = app.activate == ActivateIntent::SidebarSearch;
        if (!list.rows.empty() && (tab || (enter && (list.values || app.searchSuggestionIndex >= 0)))) {
            const int at = std::clamp(app.searchSuggestionIndex, 0,
                                      static_cast<int>(list.rows.size()) - 1);
            app.searchQuery = list.rows[static_cast<std::size_t>(at)].query;
            app.searchSuggestionIndex = -1;
            app.searchSuggestionsClosedFor.clear();
            return;
        }
        if (enter && !app.searchDrawnIds.empty()) {
            const std::string id =
                std::find(app.searchDrawnIds.begin(), app.searchDrawnIds.end(),
                          app.searchCursorId) != app.searchDrawnIds.end()
                    ? app.searchCursorId
                    : app.searchDrawnIds.front();
            open_search_hit(app, id, buckets_.parsed_query());
            ctx.set_focus(ctx.ROOT);
            app.searchFieldFocused = false;
        }
    }

    void render_search_suggestions(UIContext<InputAction>& ctx, Entity& uiRoot,
                                   AppComponent& app,
                                   const LayoutComponent::Rect& r) {
        // The keyboard runs even on an empty query: Escape's last step is
        // blurring the field it just cleared.
        drive_search_keyboard(ctx, app);
        if (app.searchQuery.empty()) return;
        if (!app.searchFieldFocused || app.bulk.selecting) return;
        if (app.searchSuggestionsClosedFor == app.searchQuery) return;
        const auto list = current_suggestions(app);
        if (list.rows.empty()) return;
        const float w = std::max(220.0f, r.width - 16.0f);
        const float h = static_cast<float>(list.rows.size()) * 30.0f + 8.0f;
        auto panel = div(
            ctx, mk(uiRoot, 8350),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(h)})
                .with_absolute_position()
                .with_translate(r.x + 8.0f, r.y + kSbTitlebarH + kSbSearchH + 2.0f)
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(4), .right = pixels(4),
                                      .bottom = pixels(4), .left = pixels(4)})
                .with_custom_background(theme::panel_bg())
                .with_border(theme::hairline_on(theme::panel_bg()), pixels(1.0f))
                .with_corner_radius(12.0f)
                .with_render_layer(12)
                .with_debug_name("sb_search_suggestions"));
        for (std::size_t i = 0; i < list.rows.size(); ++i) {
            const bool selected = static_cast<int>(i) == app.searchSuggestionIndex ||
                                  (list.values && app.searchSuggestionIndex < 0 && i == 0);
            const std::string label = list.rows[i].detail.empty()
                                          ? list.rows[i].token
                                          : list.rows[i].token + "   " + list.rows[i].detail;
            auto row = button(
                ctx, mk(panel.ent(), 1 + static_cast<int>(i)),
                ComponentConfig{}
                    .with_label(label)
                    .with_size(ComponentSize{pixels(w - 8.0f), pixels(30)})
                    .with_custom_background(selected ? theme::hover_over(theme::panel_bg())
                                                     : theme::Color{0, 0, 0, 0})
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_render_layer(12)
                    .with_debug_name("sb_search_suggestion_" + std::to_string(i)));
            if (row) {
                app.searchQuery = list.rows[i].query;
                app.searchSuggestionIndex = -1;
            }
        }
    }

    // Custom-view Home sections: placement section or both draws above the
    // thread list while work is shown and nobody is searching, eight rows
    // at a time with the view's own tally.
    void render_view_sections(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app, float panelW) {
        hanabi::prof::Scope _p("sidebar.view_sections");
        if (!app.searchQuery.empty() || app.sidebarPanel != "home" ||
            !app.savedViewId.empty())
            return;
        const auto hooks = search_hooks(app);
        const auto& shelves = Settings::get().saved_views().shelves();
        if (!savedSectionKey_.matches(app.sessionCatalogRevision,
                                      hooks.revision, shelves)) {
            savedSections_.clear();
            std::vector<const hanabi::views::SavedView*> views;
            for (const auto& v : shelves)
                if (!v.builtIn && !v.hidden &&
                    (v.placement == "section" || v.placement == "both")) {
                    views.push_back(&v);
                    savedSections_.push_back({v.id, {}, 0});
                }
            const auto now = static_cast<std::int64_t>(std::time(nullptr));
            if (!views.empty())
                for (const auto& row : app.sessions) {
                    auto facts = model::search_facts(row);
                    if (hooks.enrich) hooks.enrich(row, facts);
                    for (std::size_t i = 0; i < views.size(); ++i) {
                        if (!hanabi::views::keeps(*views[i], row, facts, now))
                            continue;
                        if (facts.unread) ++savedSections_[i].unread;
                        savedSections_[i].rows.push_back(&row);
                    }
                }
            for (auto& answer : savedSections_)
                std::sort(answer.rows.begin(), answer.rows.end(),
                          [](const api::SessionSummary* a,
                             const api::SessionSummary* b) {
                              return a->updated_at > b->updated_at;
                          });
            savedSectionKey_.store(app.sessionCatalogRevision, hooks.revision,
                                   shelves);
        }
        int base = 950;
        for (const auto& v : shelves) {
            const auto answer = std::find_if(
                savedSections_.begin(), savedSections_.end(),
                [&](const SavedSectionAnswer& a) { return a.id == v.id; });
            if (answer == savedSections_.end()) continue;
            const auto& rows = answer->rows;
            const int unread = answer->unread;
            const int tally = v.badge == "unread" ? unread
                              : v.badge == "total" ? static_cast<int>(rows.size()) : 0;
            {
                const std::string title = fmtutil::to_upper(v.name);
                const std::string count = tally > 0 ? std::to_string(tally) : "";
                auto titleRow = div(ctx, mk(parent, base++),
                    count_row(std::max(16.0f, panelW - 16.0f), 26.0f)
                        .with_margin(Margin{.left = pixels(8), .top = pixels(6)})
                        .with_debug_name("sb_view_section_" + v.id));
                hanabi::a11y::set_name(
                    titleRow.ent(),
                    title + (count.empty() ? "" : " (" + count + ")"),
                    hanabi::a11y::Role::Heading);
                render_section_title(
                    ctx, titleRow.ent(), title,
                    count.empty() ? "" : " (" + count + ")",
                    std::max(16.0f, panelW - 16.0f), 26.0f,
                    theme::text_secondary());
            }
            listContentY_ += 32.0f;
            const std::string key = "view:" + v.id;
            const bool all = sectionPages_[key] > 1;
            const std::size_t cap = all ? rows.size() : std::min<std::size_t>(rows.size(), 8);
            for (std::size_t i = 0; i < cap; ++i) {
                auto b = button(ctx, mk(parent, base++),
                    ComponentConfig{}
                        .with_label(rows[i]->title)
                        .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(25)})
                        .with_margin(Margin{.left = pixels(8)})
                        .with_transparent_bg()
                        .with_custom_hover_bg(theme::row_hover_wash())
                        .with_custom_text_color(theme::text_primary())
                        .with_font_size(theme::type::LIST_ROW)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_corner_radius(6.0f)
                        .with_debug_name("sb_view_section_row_" + rows[i]->id));
                listContentY_ += 25.0f;
                if (b) app.requestOpenTab = rows[i]->id;
            }
            if (rows.size() > 8) {
                const std::string count = std::to_string(rows.size() - 8);
                auto b = button(ctx, mk(parent, base++),
                    count_row(150.0f, 24.0f)
                        .with_margin(Margin{.left = pixels(8)})
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_debug_name("sb_view_section_more_" + v.id));
                hanabi::a11y::set_name(b.ent(),
                                       all ? "Show less"
                                           : "Show " + count + " more");
                // A control label, where the section expander above is a
                // list row and keeps the row's size.
                numeric_text::render(
                    ctx, b.ent(), all ? "Show less" : "Show " + count + " more",
                    24.0f, theme::text_secondary(), theme::type::DESIGN_BUTTON_PT,
                    false, afterhours::colors::FontWeight::Medium);
                listContentY_ += 24.0f;
                if (b) sectionPages_[key] = all ? 1 : 2;
            }
            base += 40;
        }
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
        snippet_.reset();
        if (q.empty() || buckets_.parsed_query().text.empty()) return;
        // The index quotes the line it matched on, tool lines included and
        // labelled as such. A title-only hit shows no snippet rather than
        // an unrelated preview with nothing lit in it.
        snippet_ = app.searchIndex.index.snippet(s.id, buckets_.parsed_query());
        if (snippet_) out = snippet_->text;
    }

    // The snippet line itself. NO padding: the highlight bands are placed from
    // the element's own rect plus the renderer's text margin (gap #51), so a
    // padded element would put the text somewhere the bands are not. The
    // indent is a margin, which moves the element and its text together.
    void render_snippet(UIContext<InputAction>& ctx, Entity& parent,
                        const std::string& text, const std::string&,
                        float panelW) {
        const float indent = 17.0f;
        const std::string chip =
            snippet_ ? std::string(hanabi::search::line_chip(snippet_->kind)) : "";
        const std::string more = snippet_ ? snippet_->more_line() : "";
        std::string shown = text;
        if (!more.empty()) shown += "  \xc2\xb7  " + more;
        float x = indent;
        auto line = div(ctx, mk(parent, 4),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kSnippetH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sb_snippet_line"));
        if (!chip.empty()) {
            div(ctx, mk(line.ent(), 3),
                ComponentConfig{}
                    .with_label(chip)
                    .with_size(ComponentSize{pixels(46), pixels(14)})
                    .with_margin(Margin{.left = pixels(indent)})
                    .with_custom_background(theme::row_hover_wash())
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::CAPTION)
                    .with_alignment(TextAlignment::Center)
                    .with_corner_radius(4.0f)
                    .with_debug_name("sb_snippet_chip"));
            x += 50.0f;
        }
        float w = panelW - x - 12.0f;
        if (w < 40.0f) w = 40.0f;
        const auto ep = mk(line.ent(), 2);
        auto& sd = ep.first.get().addComponentIfMissing<ecs::LineDrawState>();
        sd.text = shown;
        sd.query.clear();
        for (const std::string& term : buckets_.parsed_query().terms) {
            if (!sd.query.empty()) sd.query += '\x1f';
            sd.query += term;
        }
        ecs::LineDrawState* sdp = &sd;
        div(ctx, ep,
            ComponentConfig{}
                .with_label(shown)
                .with_size(ComponentSize{pixels(w), pixels(kSnippetH)})
                .with_margin(Margin{.left = pixels(chip.empty() ? indent : 4.0f)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_on_draw_bg([sdp](RectangleType r) {
                    std::size_t at = 0;
                    while (at < sdp->query.size()) {
                        const std::size_t cut = sdp->query.find('\x1f', at);
                        hanabi::snippet_highlight::draw(
                            r, sdp->text,
                            sdp->query.substr(at, cut == std::string::npos
                                                      ? cut
                                                      : cut - at),
                            theme::type::SM);
                        if (cut == std::string::npos) break;
                        at = cut + 1;
                    }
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
                                         float panelW,
                                         const std::string& sectionKey = "") {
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

        // The wash fills the padded row and pads its content 4, and the
        // row's own leading inset is 8, so the mark slot stands 12 in from
        // the card and title ink 34 in. The preview crop says the same:
        // titles at x=38 with the card at 4, section headings at 35
        // because a header spends only its 8. Only the trailing 4 comes
        // off the row itself. A selected row draws stripe at 25% and hover
        // never stacks on it.
        bool selected = false;
        for (const auto& pane : app.panes)
            if (pane.selectedId == s.id) selected = true;
        if (!app.searchQuery.empty() && app.searchCursorId == s.id) selected = true;
        const theme::Color selectedFill =
            theme::selected_wash();
        auto row = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(panelW - 4.0f), pixels(kRowHeight)})
                .with_margin(Margin{.right = pixels(4)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(5),
                                      .right = pixels(4),
                                      .bottom = pixels(5),
                                      .left = pixels(12)})
                .with_custom_background(selected ? selectedFill
                                                 : theme::Color{0, 0, 0, 0})
                .with_custom_hover_bg(selected ? selectedFill
                                               : theme::row_hover_wash())
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Release)
                .with_corner_radius(6.0f)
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
        bool rowHot = false;
        // Bake the hover wash into the row's BASE fill whenever the pointer is
        // anywhere in the row's subtree, so the fill never flickers as hot moves
        // between the row and its star (see note above).
        {
            rowHot = ctx.mouse_in_subtree(row.ent().id) ||
                     ctx.mouse_was_in_subtree(row.ent().id) ||
                     hanabi::test_hooks::force_hover("row:" + s.id);
            if (rowHot && !selected) {
                if (row.ent().has<afterhours::HasColor>())
                    row.ent()
                        .get<afterhours::HasColor>()
                        .set(theme::row_hover_wash());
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
        // One decision for the row (thread_model.h): everything below draws
        // from `marks` and the title's width is priced from it as well.
        const model::RowMarks marks = model::row_marks(
            s, row_mark_choices(), archived, sectionKey == "pinned", hasChildren);
        // A parent whose status mark is off folds with a plain chevron. The
        // marked fold carries the mark's colour, so keeping it would give
        // back in ink what the switch took away in shape.
        const bool wantsAttention =
            marks.status && mark != SidebarGlyph::Idle && mark != SidebarGlyph::Done;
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
            // Off, the slot stands empty rather than going away. A parent's
            // chevron and a bulk radio live in the same slot and the headings
            // align to it, so a row that dropped it would start its title
            // somewhere its neighbours don't.
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(kGlyphW), pixels(20)})
                    .with_transparent_bg()
                    .with_font_size(FontSize::Small)
                    .with_roundness(0.0f)
                    .with_on_draw_fg([mark, show = marks.status,
                                      failed = s.tag == api::ThreadTag::Failed,
                                      moment = row_moment(s, mark, s.tag == api::ThreadTag::Failed)](RectangleType rect) {
                        if (show)
                            draw_mark(rect, mark, theme::chrome::sidebar(), failed, moment);
                    })
                    .with_debug_name(marks.status ? "row_glyph" : "row_glyph_slot"));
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

        // One ink for every live title; unread goes bold and archived mutes.
        // There's no face, star or "N new" on an ordinary row:
        // unread is a trailing stripe dot, counts stay fixed while the
        // title truncates, and the age reads now/Nm/Nh/Nd forever.
        const int unread = s.muted ? 0
                                   : hanabi::read_cursor::unread_count(
                                         s.last_seq, Settings::get().get_read_seq(s.id));
        theme::Color titleColor = theme::text_primary();
        if (archived) titleColor = theme::text_secondary();
        if (app.rowDrag.live && app.rowDrag.sessionId == s.id)
            titleColor = theme::text_secondary();

        // The age has its own choice now. It rode the transcript's
        // timestamps, which meant the only way to quieten this list was to
        // lose the times in the conversation as well.
        const std::string age =
            marks.last_updated
                ? (s.updated_at > 0
                       ? ecs::model::sidebar_age(s.updated_at, capture_clock::inbox_now())
                       : std::string("\xe2\x80\x93"))
                : std::string();
        // The whole age takes the code face, unit and all -- "now" and
        // "412d" are one column, and splitting the letter off would put
        // two faces in a four-character reading.
        const float ageW = age.empty()
                               ? 0.0f
                               : std::ceil(theme::text_px_mono(age, count_font_px())) +
                                     kAhTextInset;
        const std::string& countLabel = marks.subagent_label;
        const float countW = model::row_marks_count_width(marks);
        // The thread's own theme mark, when the reader keeps thread
        // colours on and this thread carries an accent.
        const hanabi::session_theme::Choice threadTheme =
            Settings::get().get_thread_colours()
                ? hanabi::session_theme::parse(Settings::get().get_session_theme(s.id))
                : hanabi::session_theme::Choice{};
        float trailing = model::row_marks_trailing_width(
            marks, ageW, !threadTheme.accent.empty(), unread > 0);
        // Title wins at narrow widths: trailing marks drop before the
        // title falls under a readable floor.
        const float contentW = panelW - 8.0f - 4.0f - 8.0f;
        // The renderer insets a label 5, so a 1pt margin is the 6pt glyph
        // spacing the reader sees, and the title box takes those 5 back.
        const bool marksFit = contentW - kGlyphW - 1.0f - trailing >= 40.0f;
        if (!marksFit) trailing = ageW;
        const float rowTitleW =
            std::max(16.0f, contentW - kGlyphW - 1.0f - trailing);
        const std::string_view rawTitle =
            app.generatedTitleWait.is_pending(
                s.id, s.title,
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch())
                    .count())
                ? std::string_view(api::generated_title_wait::kPendingLabel)
                : display_title_view(s.title);
        const std::string_view rowTitle =
            model::display_title_without_hide_prefix(rawTitle);
        {
            const std::string fitted = fit_to_width(
                rowTitle, theme::type::LIST_ROW, rowTitleW - kAhTextInset);
            auto titleEp = mk(row.ent(), 2);
            auto& td = titleEp.first.get().addComponentIfMissing<ecs::LineDrawState>();
            td.text = fitted;
            td.query.clear();
            if (!app.searchQuery.empty())
                for (const std::string& term : buckets_.parsed_query().terms) {
                    if (!td.query.empty()) td.query += '\x1f';
                    td.query += term;
                }
            ecs::LineDrawState* tdp = &td;
            ComponentConfig cfg = ComponentConfig{}
                .with_label(fitted)
                .with_on_draw_bg([tdp](RectangleType r) {
                    std::size_t at = 0;
                    while (at < tdp->query.size()) {
                        const std::size_t cut = tdp->query.find('\x1f', at);
                        hanabi::snippet_highlight::draw(
                            r, tdp->text,
                            tdp->query.substr(at, cut == std::string::npos
                                                      ? cut
                                                      : cut - at),
                            theme::type::LIST_ROW);
                        if (cut == std::string::npos) break;
                        at = cut + 1;
                    }
                })
                .with_size(ComponentSize{pixels(rowTitleW), pixels(18)})
                .with_margin(Margin{.left = pixels(1)})
                .with_transparent_bg()
                .with_custom_text_color(titleColor)
                .with_font_size(theme::type::LIST_ROW)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("row_title");
            if (unread > 0)
                cfg.with_font_weight(afterhours::colors::FontWeight::Bold);
            div(ctx, titleEp, cfg);
        }
        bool bellClicked = false;
        if (marksFit && !threadTheme.accent.empty()) {
            const theme::Color mark = theme::accent_color(threadTheme.accent, theme::mode());
            div(ctx, mk(row.ent(), 98),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(model::kRowTrailingMarkW), pixels(18)})
                    .with_transparent_bg()
                    .with_on_draw_fg([mark](RectangleType rc) {
                        afterhours::draw_ring_segment(
                            rc.x + rc.width * 0.5f, rc.y + rc.height * 0.5f, 0.0f,
                            hanabi::viewport::px(5.0f), 0.0f, 360.0f, 28, mark);
                    })
                    .with_debug_name("thread_colour_" + s.id));
        }
        if (marksFit && unread > 0)
            div(ctx, mk(row.ent(), 4),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(model::kRowUnreadDotW), pixels(18)})
                    .with_transparent_bg()
                    .with_on_draw_fg([](RectangleType rc) {
                        afterhours::draw_ring_segment(
                            rc.x + rc.width * 0.5f, rc.y + rc.height * 0.5f, 0.0f,
                            hanabi::viewport::px(6.0f), 0.0f, 360.0f, 28, theme::accent());
                    })
                    .with_debug_name("row_unread_dot"));
        const auto trailing_mark = [&](int mid, const char* icon, const char* dbg) {
            div(ctx, mk(row.ent(), mid),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(model::kRowTrailingMarkW), pixels(18)})
                    .with_transparent_bg()
                    .with_on_draw_fg([icon](RectangleType rc) {
                        hanabi::icons::draw_at(icon, rc.x + rc.width * 0.5f,
                                               rc.y + rc.height * 0.5f, 11.0f,
                                               theme::text_secondary());
                    })
                    .with_debug_name(dbg));
        };
        if (marksFit && marks.pin) trailing_mark(3, "pin", "row_pin");
        if (marksFit && marks.muted_bell) {
            const std::string mid = s.id;
            auto bell = button(ctx, mk(row.ent(), 5),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(model::kRowTrailingMarkW), pixels(18)})
                    .with_transparent_bg()
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.0f)
                    .with_on_draw_fg([](RectangleType rc) {
                        draw_mute_mark(rc, theme::text_secondary());
                    })
                    .with_debug_name("row_muted"));
            hanabi::a11y::set_name(
                bell.ent(), "Muted \xe2\x80\x94 this thread updates here but posts no notifications");
            if (bell.ent().has<afterhours::HasColor>())
                bell.ent().get<afterhours::HasColor>().skip_hover_override = true;
            if (bell) {
                app.requestToggleMute = mid;
                bellClicked = true;
            }
        }
        if (marksFit && marks.archive) trailing_mark(6, "archive", "row_archived_mark");
        if (marksFit && !countLabel.empty()) {
            const bool live = marks.subagent_live;
            // Measured in mono, which is wider: "12/34" is about 36 points
            // and still fits the 52 column with its trailing ten, while a
            // five-character count in the thousands gives up the spacer
            // rather than the age beside it.
            const float textW =
                std::ceil(theme::text_px_mono(countLabel, count_font_px())) + kAhTextInset;
            spacer_x(ctx, row.ent(), 7, std::max(0.0f, countW - textW - 10.0f));
            div(ctx, mk(row.ent(), 8),
                ComponentConfig{}
                    .with_label(countLabel)
                    .with_size(ComponentSize{pixels(std::min(textW + 10.0f, countW)),
                                             pixels(18)})
                    .with_transparent_bg()
                    .with_custom_text_color(live && !archived ? theme::accent()
                                                              : theme::text_secondary())
                    .with_font("mono", count_font_px())
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("row_subagent_count"));
        } else if (countW > 0.0f && marksFit) {
            spacer_x(ctx, row.ent(), 7, countW);
        }
        if (!age.empty())
            div(ctx, mk(row.ent(), 10),
                ComponentConfig{}
                    .with_label(age)
                    .with_size(ComponentSize{pixels(ageW), pixels(18)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font("mono", count_font_px())
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("row_age"));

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
        if (rowClicked && !bellClicked && !foldClicked) {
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
            } else if (!app.searchQuery.empty()) {
                app.bulk.lastOpened = s.id;
                open_search_hit(app, s.id, buckets_.parsed_query());
            } else {
                app.bulk.lastOpened = s.id;
                app.requestOpenTab = s.id;
            }
        }
        if (std::getenv("HANABI_DUMP") && (rowClicked || ctx.mouse.just_released) &&
            ctx.mouse_was_in_subtree(row.ent().id))
            std::fprintf(stderr,
                         "row click: %s rowClicked=%d bell=%d fold=%d down=%d hot=%d "
                         "active=%d focus=%lld\n",
                         s.id.c_str(), rowClicked ? 1 : 0, bellClicked ? 1 : 0,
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
