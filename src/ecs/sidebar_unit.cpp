// SidebarSystem's frame, its rail and its menus, plus the factory main.cpp
// registers. The chrome and the rows are in the units beside this one: the
// class defined whole in its header was the second-slowest compile in the
// build, and any edit to a row rebuilt the menus with it.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)
#include "system_units.h"

#include "sidebar_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_sidebar_system() {
    return std::make_unique<SidebarSystem>();
}

void render_backdrop_gpu_pass() { shell::render_gpu_fields(); }

// One carve for the whole column. The chat sections now stand in the
// fixed band and the rest scroll below, but membership still has one
// owner: carving the band separately would give a pin, a saved view or
// a search two chances to disagree about where a chat lives. Returns
// the shelf the carve used, which the list's own notes still need.
std::string SidebarSystem::rebuild_list_buckets(AppComponent& app,
                                                const std::string& q) {
    const hanabi::views::SavedView* userView =
        app.savedViewId.empty()
            ? nullptr
            : Settings::get().saved_views().find(app.savedViewId);
    if (userView != nullptr && userView->builtIn) userView = nullptr;
    model::SidebarBuckets::KeepFn keep;
    model::SidebarBuckets::KeepProbeFn keepProbe;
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
        keepProbe = [effective](
                        const api::catalog_packed::Probe& s,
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
    options.shelf = userView != nullptr ? "custom" : app.sidebarPanel;
    options.grouping = model::grouping_from(
        app.sidebarGroupingOverride.empty()
            ? Settings::get().get_session_grouping()
            : app.sidebarGroupingOverride);
    options.onlyUngrouped = Settings::get().get_only_ungrouped() &&
                            model::grouping_has_ungrouped(options.grouping);
    options.visibility = visibility_rules(app);
    options.sortOrder = Settings::get().get_sort_order();
    options.needsYouFirst = Settings::get().get_needs_you_first();
    options.snoozed = parked_snoozes(app);
    for (const auto& sp : app.spaces) options.spaceKeys.push_back("space:" + sp.id);
    for (const auto& f : app.webFolders.folders)
        options.folderKeys.push_back("folder:" + f.id);
    for (const auto& provider : app.backendSettings.chat_providers)
        options.chatSections.push_back(
            {api::chat_provider::section_key(provider.id), provider.name});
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
    const int archivedPages = std::max(1, sectionPages_["archived"]);
    auto cold = cold_rows(
        app,
        q.empty()
            ? static_cast<std::size_t>(model::kArchivedPage * archivedPages)
            : 0,
        app.rowOrder.count("archived") ? app.rowOrder["archived"]
                                        : std::vector<std::string>{});
    const bool carved = buckets_.rebuild(
        app.sessionCatalogRevision, app.sessions, q, options,
        search_hooks(app), keep, keepKey, &app.subagentSessions, &cold,
        keepProbe);
    // The keyboard order is what is drawn, sections unfolded and
    // all: a visible row cannot be missing from it. It only moves
    // when the carve does -- rebuilding its de-duplication set every
    // frame was a hash node per hit for a list that hadn't changed.
    if (q.empty()) app.searchDrawnIds.clear();
    if (!q.empty() &&
        (carved || (app.searchDrawnIds.empty() && buckets_.total_rows() > 0))) {
        app.searchDrawnIds.clear();
        std::unordered_set<std::string_view> seen;
        seen.reserve(buckets_.total_rows());
        for (const auto& section : buckets_.sections())
            for (const auto* row : section.members)
                if (seen.insert(row->id).second)
                    app.searchDrawnIds.push_back(row->id);
    }
    app.automationCount = buckets_.automation_count();
    listCarved_ = true;
    return options.shelf;
}

void SidebarSystem::for_each_with(Entity&, UIContext<InputAction>& ctx, float dt) {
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
    hanabi::status_mark::faces_on() = Settings::get().get_icon_set() == "faces";
    const auto star_id = !app->requestToggleStar.empty() ? app->requestToggleStar
                                                         : app->requestSetStarId;
    if (!star_id.empty()) {
        app->promote_cold(star_id);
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
        app->promote_cold(archive_id);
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
                // No toast for one thread. The reference reserves the
                // archive Undo for a multi-target archive, where finding
                // every row again is the hard part; one row moving out of
                // the list in front of you says what happened, and the
                // Archived view holds the way back. A write that doesn't
                // land still raises its own Retry toast.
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
        app->promote_cold(app->requestToggleMute);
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
    childIndex_.sync(app->subagentSessions, app->subagentCatalogRevision,
                     &app->coldChildren, &app->expandedParents,
                     app->expandedRevision);


    if (folded) {
        render_smart_views(ctx, panel.ent(), *app, folded, r.width);
        // Under the shelf, the reference's collapsed column
        // (D123456789..66): search as one more shelf row, the expanded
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

    // The column's order: brand, search, panels, Multiplexes, the native
    // chat providers, any configured web panels left, Saved views and
    // Filter, then the list the lit panel carves. The chats took the web
    // panels' place on purpose: they're conversations, and burying them
    // under Personal made a reader scroll a backend's worth of threads
    // to reach a chat they'd just had.
    const bool viewsOpen = true;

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

    app->bulkVisibleOrderShown.swap(app->bulkVisibleOrder);  // both keep capacity
    app->bulkVisibleOrder.clear();
    listCarved_ = false;
    dragClipH_ = 0.0f;
    int shown = 0;
    rowsRendered_ = 0;
    rowsMatched_ = 0;
    rowsFirst_ = 0;
    listContentY_ = 0.0f;
    listRowIndex_ = 0;
    auditFirstSet_ = false;
    if (app->bulk.selecting) render_bulk_bar(ctx, panel.ent(), *app, r.width);
    else render_search(ctx, panel.ent(), *app, r.width);
    const std::string q = app->searchQuery;
    // Any real query hides the fixed band outright: filtering the shelf
    // by name lost to hiding it, and the results get the room. Provider
    // chats aren't lost with it -- the carve below puts their sections
    // back in the results while a query stands.
    const bool searching =
        q.find_first_not_of(" \t") != std::string::npos;
    if (!searching) {
        render_smart_views(ctx, panel.ent(), *app, folded, r.width);
        render_multiplexes(ctx, panel.ent(), *app, r.width);
    }
    // After the panels, so a panel click carves the list it just lit in
    // this same frame; before the band, which draws its chat sections.
    std::string listShelf;
    if (!app->subagentSidebarOpen)
        listShelf = rebuild_list_buckets(*app, q);
    if (!searching) {
        shown += render_chat_sections(ctx, panel.ent(), *app, q, r.width);
        render_web_panels(ctx, panel.ent(), *app, r.width);
    }
    // Measured after the band, because a chat section's own header can
    // have folded it on this frame's click.
    columnTop_ = measure_column(*app, false);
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
    // Overlay scrollers, the way the reference app's list has them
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
    // each named group, then the unfiled catch-all. This mirrors the reference app's
    // Space sections and prevents nonempty workspace rows from vanishing.

    // Live search filter: when the query is non-empty, only matching rows
    // render. Track whether ANY row survived so we can show a no-results
    // empty state.
    if (!app->subagentSidebarOpen && subagentAllRevision_ != 0) {
        // The archived half goes back to disk with the mode.
        subagentCold_.clear();
        subagentAll_.clear();
        subagentAll_.shrink_to_fit();
        subagentOrdered_.clear();
        subagentAllRevision_ = 0;
        subagentOrderKey_ = {};
    }
    if (app->subagentSidebarOpen) {
        shown += render_subagent_sidebar(ctx, scroll.ent(), *app, q, r.width);
    } else {
        if (!q.empty()) render_search_notes(ctx, scroll.ent(), *app, r.width);
        if (listShelf == "pinned")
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
            // The band above already drew these; a search is the one
            // state that puts them back among the results.
            if (!searching && model::is_chat_section(section.key)) continue;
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
                            hanabi::status_mark::faces_motion().reduceMotion);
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
    hanabi::test_hooks::row_audit_counts() = {rowsRendered_, rowsMatched_,
                                              rowsFirst_};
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

void SidebarSystem::render_rail_search(UIContext<InputAction>& ctx, Entity& parent,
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
            .with_padding(Padding{.top = pixels(0), .right = pixels(0),
                                  .bottom = pixels(0), .left = pixels(0)})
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

void SidebarSystem::render_rail_dots(UIContext<InputAction>& ctx, Entity& parent,
                      Entity& uiRoot, AppComponent& app,
                      const LayoutComponent::Rect& r) {
    // The list, rebuilt only when the catalog or the switch moves.
    if (railRevision_ != app.sessionCatalogRevision ||
        railShowAuto_ != app.showAutomation) {
        railSessions_.clear();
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

void SidebarSystem::render_rail_card(UIContext<InputAction>& ctx, Entity& uiRoot,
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

std::string SidebarSystem::rail_peek_line(AppComponent& app, const api::SessionSummary& s) {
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

void SidebarSystem::render_row_menu(UIContext<InputAction>& ctx, Entity& uiRoot,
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
        OpenForkSource,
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
        DeleteChat,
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
    const bool providerChat = api::chat_provider::is_id(target->id);
    const api::Client* owner = app.client_for(target->id);
    if (!providerChat)
        add("Companion", "row_menu_companion", Action::Companion, "companion",
            !alreadyOpen);
    divider("row_menu_divider_split");
    add("Rename\xe2\x80\xa6", "row_menu_rename", Action::Rename, "rename",
        !(owner && owner->supports_rename()));
    add("Fork Session", "row_menu_fork", Action::Fork, "fork",
        !(owner && owner->supports_fork()));
    // The way back. The catalog carries a fork's provenance and nothing
    // drew it, so a fork whose source's tab had closed was a dead end --
    // the reader had to remember a title and go searching. Absent rather
    // than dimmed on a session that isn't a fork, the way the combined
    // archive row is absent once archived. No catalog lookup for the
    // source's title, and none to decide whether to offer it: the source
    // may be archived or unlisted, and opening a named session already
    // outruns the list.
    if (!api::fork_source_of(*target).empty())
        add("Open Fork Source", "row_menu_open_fork_source",
            Action::OpenForkSource, "open_fork_source");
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
        if (!providerChat)
            leaf("Copy Weblink", "row_menu_copy_weblink", "copy_weblink", !webBase);
        leaf("Copy Deeplink", "row_menu_copy_deeplink", "copy_deeplink", false);
        leaf("Copy Session ID", "row_menu_copy_id", "copy_id", false);
        items.push_back(std::move(m));
        actions.push_back(Action::Copy);
    }
    if (!providerChat) {
        add("Share\xe2\x80\xa6", "row_menu_share", Action::Share, "share");
        add("Open in Web", "row_menu_open_web", Action::OpenWeb, "open_web", !webBase);
    }
    divider("row_menu_divider_copy");
    add("Export to Clipboard", "row_menu_export_clipboard", Action::ExportClipboard,
        "export_clipboard", app.session_with_messages(target->id) == nullptr);
    divider("row_menu_divider_export");
    if (const api::Session* attached = app.session_with_messages(target->id);
        attached != nullptr && owner && owner->supports_halt()) {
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
    if (owner && owner->supports_inbox_state()) {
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
    if (owner && owner->supports_refile() && !app.spaces.empty()) {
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
    if (!providerChat && app.client && app.client->supports_web_routes()) {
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
    if (providerChat)
        add("Delete chat", "row_menu_delete_chat", Action::DeleteChat,
            "delete_chat", false, true);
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
            case Action::OpenForkSource: {
                // Read at click time off the row the pick resolved against,
                // then an ordinary open: an existing tab is focused, a
                // closed one comes back the way a sidebar click brings it.
                const api::SessionSummary* fork = app.find_summary(targetId);
                const std::string source =
                    fork != nullptr ? api::fork_source_of(*fork) : std::string();
                if (!source.empty()) {
                    app.requestOpenTab = source;
                    app.requestOpenTabPane = app.focusedPane;
                    app.requestOpenTabKeep = false;
                    app.requestOpenTabPin = false;
                }
                break;
            }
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
                        app.find_summary(targetId),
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
            case Action::DeleteChat:
                app.requestDeleteChat = targetId;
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

std::optional<std::string> SidebarSystem::run_simple_menu(
    UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app,
    const std::string& scope, const char* dbg, const char* title,
    const std::vector<hanabi::surface::MenuItem>& items, int base) {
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

void SidebarSystem::select_panel(AppComponent& app, const std::string& id) {
    if (id == "artifacts") {
        // A pane, not a carve: the library opens and the sidebar selection
        // stays exactly where it was.
        app.requestOpenTab = model::surface_tab_id(model::Surface::Artifacts);
        app.requestOpenTabKeep = true;
        app.view = SmartView::Chat;
        return;
    }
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

void SidebarSystem::render_saved_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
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
        const auto count_row = [&](const auto& row) {
            auto facts = model::search_facts(row);
            if constexpr (std::is_same_v<
                              std::decay_t<decltype(row)>,
                              api::catalog_packed::Probe>) {
                if (hooks.enrichProbe) hooks.enrichProbe(row, facts);
            } else if (hooks.enrich) {
                hooks.enrich(row, facts);
            }
            for (const auto* v : views) {
                if (!hanabi::views::keeps(*v, row, facts, now)) continue;
                if (v->badge == "unread" && !facts.unread) continue;
                ++savedMenuCounts_[v->id];
            }
        };
        for (const auto& row : app.sessions) count_row(row);
        if (std::any_of(views.begin(), views.end(), [](const auto* v) {
                return v->scope == hanabi::views::Scope::Archived ||
                       v->scope == hanabi::views::Scope::Spaces;
            })) {
            const auto cold = cold_rows(app, 0);
            cold.scanProbes(count_row);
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

void SidebarSystem::render_list_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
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
             {"Folder (web app)", "folder"}, {"Space (the server)", "space"},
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

void SidebarSystem::render_folder_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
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

void SidebarSystem::render_view_menu(UIContext<InputAction>& ctx, Entity& uiRoot,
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

}  // namespace ecs
