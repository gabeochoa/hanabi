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
    options.settlement = settlement_inputs();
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
                lifecycle_apply(*app, {starred ? hanabi::lifecycle::Verb::Pin
                                               : hanabi::lifecycle::Verb::Unpin,
                                       {s.id}});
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
                // One thread gets the same five seconds of undo as a
                // selection does. A row leaving the list says what
                // happened, but it doesn't give you a way back that
                // doesn't start with remembering the title. A write that
                // doesn't land still raises its own Retry toast.
                lifecycle_apply(*app, {nowArchived
                                           ? hanabi::lifecycle::Verb::Archive
                                           : hanabi::lifecycle::Verb::Unarchive,
                                       {s.id},
                                       std::nullopt,
                                       directed});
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
    {
        // Last frame's sections, and what a live drag would do if it
        // ended under the pointer right now. Snoozed is a shelf of its
        // own here rather than a Home section, so carrying a row out
        // of its band altogether is how you wake it by drag.
        namespace lc = hanabi::lifecycle;
        app->lifecycle.bands_shown.swap(app->lifecycle.bands);
        app->lifecycle.bands.clear();
        if (app->lifecycle.range.active() &&
            hanabi::keys::pressed(hanabi::keys::kEscape)) {
            app->lifecycle.range.cancelled = true;
            app->lifecycle.range.ids.clear();
        }
        app->lifecycle.drop.reset();
        app->lifecycle.drop_section.clear();
        const auto& drag = app->rowDrag;
        if (drag.live && ctx.mouse.pos.x >= r.x &&
            ctx.mouse.pos.x <= r.x + r.width) {
            const lc::Section from = lc::section_of(drag.folderKey);
            const lc::Band* band =
                lc::band_at(app->lifecycle.bands_shown, ctx.mouse.pos.y);
            if (band != nullptr && band->key != drag.folderKey) {
                app->lifecycle.drop =
                    lc::drop_verb(from, lc::section_of(band->key));
                if (app->lifecycle.drop) app->lifecycle.drop_section = band->key;
            } else if (band == nullptr && from == lc::Section::Snoozed) {
                app->lifecycle.drop = lc::Verb::Wake;
            }
        }
    }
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
    const auto& settlement = settlement_inputs();
    if (railRevision_ != app.sessionCatalogRevision ||
        railShowAuto_ != app.showAutomation ||
        !(railSettlement_ == settlement)) {
        railSessions_.clear();
        const auto snoozed = parked_snoozes(app);
        const auto rules = visibility_rules(app);
        for (const api::SessionSummary& s : app.sessions)
            if (rail::shows(s, rules, snoozed) &&
                !model::settlement_of(s, false, settlement).settled)
                railSessions_.push_back(s.id);
        railRevision_ = app.sessionCatalogRevision;
        railShowAuto_ = app.showAutomation;
        railSettlement_ = settlement;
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


}  // namespace ecs
