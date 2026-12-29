// The settings sheet, with the shortcuts sheet and the theme rotation
// it already includes.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)
#include "system_units.h"

#include "settings_system.h"
#include "connect_service.h"
#include "shortcuts_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_settings_system() {
    return std::make_unique<SettingsSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_shortcuts_system() {
    return std::make_unique<ShortcutsSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_theme_rotation_system() {
    return std::make_unique<ThemeRotationSystem>();
}

void SettingsSystem::for_each_with(Entity&, UIContext<InputAction>& ctx, float dt) {
    dt_ = dt;
    hanabi::prof::Scope _sys("system.settings");
    auto* app = find_singleton<AppComponent>();
    if (!app) return;

    // A Butterfly round trip outlives the sheet and the Settings tab
    // alike, so it's polled before either one decides whether to draw.
    drive_butterfly_work(*app);
    drain_reapply(*app);
    // Apply a PENDING font swap at the top of the frame, BEFORE any text is
    // rendered this frame — mutating the FontManager's DEFAULT_FONT handle
    // mid-render (from a click handler) can leave the in-flight render using
    // a stale/half-updated font handle (freeze/crash risk). Deferring the
    // load_font to frame-top makes the swap atomic w.r.t. rendering.
    apply_pending_font();

    if (!app->showSettings) {
        if (wasOpen_) release_focus(ctx, *app);
        wasOpen_ = false;
        if (restoreFrames_ > 0) {
            --restoreFrames_;
            ctx.set_focus(restoreId_);
        }
        render_connect_service_sheet(ctx, *app);
        return;
    }

    ctx.theme.background = theme::panel_bg();
    ctx.theme.font_muted = theme::text_secondary();

    // Fetch account/settings from the backend ONCE when the overlay opens
    // (so the user can verify setup). The loader services requestSettings on
    // a worker; we only kick it when idle + not already loaded. Read-only.
    if (app->settingsState == ecs::LoadState::Idle && !app->requestSettings)
        app->requestSettings = true;

    // Keep themeChoice in sync with the look the app booted with
    // (main.cpp applies the persisted theme via theme::set_look at startup
    // but doesn't touch themeChoice). Reconcile to the look's own name
    // (light / dark / classic / win95); leave an explicit "system" intact.
    if (app->themeChoice != "system") app->themeChoice = theme::choice_for_look(theme::look());

    if (!wasOpen_) adopt_open_state(ctx, *app);
    else if (!app->settingsRoute.empty()) follow_route(*app);
    wasOpen_ = true;

    if (app->escape == EscapeIntent::CloseSettings) {
        if (!app->settingsQuery.empty()) {
            clear_query(*app);
            return;
        }
        // Escape leaves the SURFACE alone: the reference's Escape in a
        // settings pane clears the query and drops focus, and a tab is
        // not something Escape closes (its × is). Nothing to set here --
        // showSettings is derived from the pane's selected id.
        release_focus(ctx, *app);
        wasOpen_ = false;
        return;
    }

    Entity& uiRoot = ui_imm::getUIRootEntity();
    const float sw = hanabi::viewport::width();
    const float sh = hanabi::viewport::height();

    cat::Pane pane = current_pane(*app);
    const std::vector<const cat::Row*> paneRows = visible_rows(pane);
    const std::vector<cat::Hit> hits = cat::search(app->settingsQuery);
    const bool searching = !cat::normalize_query(app->settingsQuery).empty();

    cat::Stops stops;
    stops.content = static_cast<int>(content_stops(pane, paneRows).size());
    stops.searching = searching;
    stops.results = static_cast<int>(hits.size());
    // Settings answers the keyboard only while the keyboard is in it.
    // In a tab that isn't a given any more: F6 can leave for the sidebar
    // or the other pane's composer, and Tab there used to walk a focus
    // in Settings nobody could see while the caret stayed where it was.
    // A sheet still owns everything behind its scrim.
    const bool keyboardHere =
        app->settingsHostW <= 0.0f ||
        app->workspaceFocus.current == model::WorkspaceArea::None ||
        app->workspaceFocus.current == model::WorkspaceArea::Pane;
    if (!app->connectService.open && keyboardHere)
        apply_keyboard(ctx, *app, stops, hits, paneRows);

    const cat::Focus focus = read_focus(*app, stops);

    // Hosted by a TAB: the pane hands over its content rect and the
    // panel fills it. No scrim, no floating card, no close button of its
    // own -- the tab's × is how it closes, the way every other tab does.
    const bool hostedInTab = app->settingsHostW > 0.0f;
    const float wantedPh = kHeaderH + kBodyH;
    hanabi::surface::Rect panelRect =
        hanabi::surface::centered(sw, sh, kPanelW, wantedPh);
    if (hostedInTab)
        panelRect = hanabi::surface::Rect{app->settingsHostX,
                                          app->settingsHostY,
                                          app->settingsHostW,
                                          app->settingsHostH};
    active_panel_w_ = panelRect.width;
    const float ph = panelRect.height;
    // Settings keeps its own pane list inside the pane, the way the
    // reference's captures draw it: app sidebar, pane list, form.
    // Hosting the list in the app sidebar squashed it under the shelf
    // and left the form a 700pt card in a 1100pt window. Below the
    // width a list and a readable form can share, the list becomes
    // the icon rail and search moves over the form.
    const bool rail = panelRect.width < 600.0f;
    const float navW = rail ? kNavRailW : nav_width();
    const float bodyViewH = std::max(
        40.0f, ph - (hostedInTab ? 0.0f : kHeaderH) -
                   (rail ? kSearchRowH : 0.0f));
    const float px = panelRect.x;
    const float py = panelRect.y;

    // Dimmed full-window backdrop. The UI fill pipeline has alpha blending
    // disabled (afterhours gap #13), so pre-blend a translucent black over
    // the window background via theme::over to get a real "dim" instead of
    // an opaque black slab.
    // Click-outside-to-close: the backdrop spans the whole window and sits
    // UNDER the panel, but the immediate-mode button reports a click for
    // ANY press while the cursor is over its (full-window) rect — including
    // presses that land on the panel drawn on top of it. That fired the
    // dismiss on every click inside the modal (the reported bug). Fix: only
    // dismiss when the cursor is genuinely OUTSIDE the panel rect. Esc-close
    // still works (handled above); clicks on rows/labels/empty panel space
    // now do nothing.
    // The scrim belongs to a sheet over the window. A tab has no scrim:
    // the pane IS the settings surface, and the sidebar beside it stays
    // live, which is how the reader gets back to a conversation.
    bool backdrop = false;
    if (!hostedInTab)
        backdrop = static_cast<bool>(
            button(ctx, mk(uiRoot, 8000),
                   hanabi::surface::scrim(sw, sh, 10)
                       .with_debug_name("settings_backdrop")));
    if (backdrop) {
        const bool insidePanel = afterhours::ui::is_mouse_inside(
            ctx.mouse.pos, RectangleType{px, py, panelRect.width, ph});
        // The sidebar HOSTS the pane list while this sheet is open, so a
        // press there is navigation, not a reach past the sheet. Treat the
        // host's column as part of the surface: dismissing on a click that
        // was choosing a pane is the same bug the panel-rect check above
        // was added for, one column further left.
        const bool insideHost =
            layout_sidebar_rect().width > 0.0f &&
            afterhours::ui::is_mouse_inside(ctx.mouse.pos,
                                            layout_sidebar_rect());
        // Dead while hosted in a tab (backdrop is false above): a tab
        // has no outside to click. Kept for the sheet path.
        if (!insidePanel && !insideHost) {
            app->showSettings = false;
            release_focus(ctx, *app);
            wasOpen_ = false;
            return;
        }
    }

    auto panelCfg = hanabi::surface::sheet(panelRect, hostedInTab ? 2 : 11)
            .with_debug_name("settings_panel");
    // No sheet padding in either host: the pane list owns its 8pt
    // search inset and the form owns its 20pt, so a 24pt sheet pad
    // underneath paid every inset twice.
    panelCfg.with_padding(Padding{});
    if (hostedInTab)
        panelCfg.with_transparent_bg()
            .with_border(theme::Color{0, 0, 0, 0}, pixels(0.0f))
            .with_roundness(0.0f);
    auto panel = div(ctx, mk(uiRoot, 8010), panelCfg);

    render_header(ctx, panel.ent(), *app);
    const float bodyW = panelRect.width;
    if (rail) render_search_field(ctx, panel.ent(), *app, bodyW);
    auto body = div(ctx, mk(panel.ent(), 500),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(bodyW), pixels(bodyViewH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("settings_body"));
    if (rail) {
        if (searching)
            render_results(ctx, body.ent(), *app, hits,
                           std::min(240.0f, bodyW * 0.55f), bodyViewH, focus);
        else
            render_nav(ctx, body.ent(), *app, pane, navW, bodyViewH, true, focus);
    } else {
        auto listCol = div(ctx, mk(body.ent(), 60),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(navW), pixels(bodyViewH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(theme::chrome::sidebar())
                .with_roundness(0.0f)
                .with_debug_name("settings_list_column"));
        render_search_field(ctx, listCol.ent(), *app, navW);
        if (searching)
            render_results(ctx, listCol.ent(), *app, hits, navW,
                           bodyViewH - kSearchRowH, focus);
        else
            render_nav(ctx, listCol.ent(), *app, pane, navW,
                       bodyViewH - kSearchRowH, false, focus);
        div(ctx, mk(body.ent(), 61),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(1), pixels(bodyViewH)})
                .with_custom_background(theme::hairline_on(theme::panel_bg()))
                .with_roundness(0.0f)
                .with_debug_name("settings_list_rule"));
    }
    const float listW = rail && searching
                            ? std::min(240.0f, bodyW * 0.55f)
                            : navW + (rail ? 0.0f : 1.0f);
    render_pane_column(ctx, body.ent(), *app, pane, paneRows,
                       std::max(80.0f, bodyW - listW), bodyViewH, focus,
                       searching);

    if (focusAnchor_ == 0 && hosted_focus_anchor() != 0)
        focusAnchor_ = hosted_focus_anchor();
    hosted_focus_anchor() = 0;
    // A SHEET may hold the keyboard for as long as it is up -- nothing
    // else is reachable behind it. A TAB may not: the other pane's
    // composer is right there, and re-taking the caret every frame made
    // it impossible to type in it while Settings was open in the pane
    // beside it. Hosted in a tab, the grab is spent once (the frames
    // counter the open sets) and then the caret belongs to whoever
    // takes it.
    if (!ctx.mouse.just_pressed && !app->connectService.open) {
        if (focus.zone == cat::Zone::Search) {
            // Hosted in a tab, the grab may KEEP the caret but never
            // TAKE it: re-focusing the field it already owns is what
            // makes keyboard navigation in the results work, while
            // stealing it back from another pane's composer is what
            // made that composer untypable. A sheet still grabs
            // unconditionally -- nothing else is reachable behind it.
            const bool holdsIt = ctx.focus_id == searchFieldId_;
            const bool nobodyHasIt = ctx.focus_id == ctx.ROOT;
            const bool mayGrab = app->settingsHostW <= 0.0f ||
                                 searchFocusFrames_ > 0 || holdsIt ||
                                 nobodyHasIt;
            if (searchFocusFrames_ > 0) --searchFocusFrames_;
            if (mayGrab) ctx.set_focus(searchFieldId_);
        } else if (focusAnchor_ != 0) {
            // The row anchor follows the search field's rule: hosted in
            // a tab it may keep the caret, never take it. It re-focused
            // its row on every frame that wasn't a press, so a click on
            // the other pane's composer lasted one frame whenever a
            // settings row held the anchor. "Keeping" has to include
            // the row the anchor moved FROM and the search field, or
            // Tab and the arrows would stop moving within the panel:
            // those are the focuses Settings itself last owned. A
            // composer (or anything else outside) isn't one of them,
            // so the anchor leaves it alone until the reader clicks
            // back into Settings.
            const bool holdsIt = ctx.focus_id == focusAnchor_ ||
                                 ctx.focus_id == lastAnchor_ ||
                                 ctx.focus_id == searchFieldId_;
            const bool nobodyHasIt = ctx.focus_id == ctx.ROOT;
            if (app->settingsHostW <= 0.0f || holdsIt || nobodyHasIt) {
                ctx.set_focus(focusAnchor_);
                lastAnchor_ = focusAnchor_;
            }
        }
    }
    focusAnchor_ = 0;

    if (app->settingsRevealFrames > 0) --app->settingsRevealFrames;
    if (app->settingsRevealFrames == 0) app->settingsRevealRow.clear();
    render_connect_service_sheet(ctx, *app);
}

void SettingsSystem::apply_keyboard(UIContext<InputAction>& ctx, AppComponent& app,
                    const cat::Stops& stops,
                    const std::vector<cat::Hit>& hits,
                    const std::vector<const cat::Row*>& paneRows) {
    // A chord pressed at a recorder belongs to the recorder, Tab and
    // the arrows included.
    if (app.shortcutRecording >= 0 || app.triageRecording >= 0 ||
        app.globalRecording >= 0)
        return;
    cat::Focus f = read_focus(app, stops);
    const std::vector<ContentStop> content =
        content_stops(current_pane(app), paneRows);
    const ContentStop* here =
        f.zone == cat::Zone::Content && f.index < static_cast<int>(content.size())
            ? &content[static_cast<size_t>(f.index)]
            : nullptr;
    // Every move below really does move this ring, arrows included, so
    // it comes out the way Tab brings it out (ui/focus_visible.h).
    const auto land = [&](const cat::Focus& next) {
        hanabi::ui::focus_visible::armed() = true;
        write_focus(app, next);
        if (next.zone == cat::Zone::Search) searchFocusFrames_ = 2;
        if (next.zone == cat::Zone::Nav && !stops.searching &&
            next.index != f.index)
            select_pane_from_nav(app, next.index);
    };

    const bool shift = ctx.is_held_down(InputAction::WidgetMod);
    if (ctx.pressed(InputAction::WidgetNext)) {
        // Tab through the pane list doesn't select as it goes; the
        // arrows do. That split is older than this function and the
        // tests hold it, so land() only selects for a move inside Nav.
        const cat::Focus next =
            shift ? cat::focus_prev(f, stops) : cat::focus_next(f, stops);
        hanabi::ui::focus_visible::armed() = true;
        write_focus(app, next);
        if (next.zone == cat::Zone::Search) searchFocusFrames_ = 2;
        return;
    }

    if (f.zone != cat::Zone::Search) {
        int delta = 0;
        if (hanabi::keys::pressed(hanabi::keys::kDown)) delta = +1;
        if (hanabi::keys::pressed(hanabi::keys::kUp)) delta = -1;
        if (delta != 0) {
            land(cat::focus_step_in_zone(f, stops, delta));
            return;
        }
        // Home and End belong to a caret when there is one.
        const bool caret = here != nullptr && here->text;
        if (!caret && hanabi::keys::pressed(hanabi::keys::kHome)) {
            land(cat::focus_jump_in_zone(f, stops, -1, true));
            return;
        }
        if (!caret && hanabi::keys::pressed(hanabi::keys::kEnd)) {
            land(cat::focus_jump_in_zone(f, stops, +1, true));
            return;
        }
        if (hanabi::keys::pressed(hanabi::keys::kPageDown)) {
            land(cat::focus_jump_in_zone(f, stops, +1, false));
            return;
        }
        if (hanabi::keys::pressed(hanabi::keys::kPageUp)) {
            land(cat::focus_jump_in_zone(f, stops, -1, false));
            return;
        }
    }

    if (f.zone == cat::Zone::Search &&
        hanabi::keys::pressed(hanabi::keys::kDown) &&
        stops.nav_stops() > 0) {
        hanabi::ui::focus_visible::armed() = true;
        write_focus(app, cat::Focus{cat::Zone::Nav, 0});
        return;
    }

    const bool enter = app.activate == ActivateIntent::Settings;
    const bool space = f.zone != cat::Zone::Search &&
                       hanabi::keys::pressed(hanabi::keys::kSpace);
    if (!enter && !space) return;

    if (f.zone == cat::Zone::Nav) {
        if (stops.searching) {
            if (f.index < static_cast<int>(hits.size()))
                reveal(app, hits[static_cast<size_t>(f.index)]);
        } else {
            select_pane_from_nav(app, f.index);
        }
        return;
    }
    if (here == nullptr || here->text) return;
    if (here->control.empty()) {
        pendingActivate_ = here->row;
        return;
    }
    // A loose control is a real button. Enter already presses a focused
    // button in post-layout, so only Space needs saying here, and it
    // says it the same way: the listener goes down and the button reads
    // it on the next frame.
    if (space && !enter) pendingControlPress_ = here->control;
}

std::vector<SettingsSystem::ContentStop> SettingsSystem::content_stops(
    cat::Pane pane, const std::vector<const cat::Row*>& paneRows) const {
    if (contentStopsPane_ == cat::pane_info(pane).slug && !contentStops_.empty())
        return contentStops_;
    std::vector<ContentStop> out;
    for (const cat::Row* row : paneRows) out.push_back({row->id, "", false});
    return out;
}

bool SettingsSystem::row_controls_are_stops(std::string_view id, bool& keepRow) {
    // Rows whose controls do different things from each other. A grouped
    // choice -- segments, swatches, a picker, a stepper -- isn't here,
    // because its controls all answer one question and Enter steps it.
    keepRow = id == "background" || id == "memory_usage" ||
              id == "notifications_permission" || id == "screen_recording" ||
              id == "accessibility_permission" || id == "labs_web";
    if (keepRow) return true;
    return id == "open_at_login" || id == "export" || id == "import_prefs" ||
           id == "memory_files" || id == "templates" ||
           id == "restore_views" || id == "services" || id == "version" ||
           id == "quiet_preset" || id == "minimap_marks";
}

void SettingsSystem::collect_controls(
    Entity& root, const std::string& row, std::vector<ContentStop>& out,
    std::vector<std::pair<std::string, afterhours::EntityID>>& ids) {
    const std::string name =
        root.has<afterhours::ui::UIComponentDebug>()
            ? root.get<afterhours::ui::UIComponentDebug>().name()
            : std::string();
    // The background row keeps its grouped stop for the presets; the
    // colour discs and the photo's buttons are the distinct controls
    // riding under it, so only those join the walk.
    const bool backgroundExtra =
        row != "background" ||
        name.rfind("settings_background_colour_", 0) == 0 ||
        name == "settings_background_photo_choose" ||
        name == "settings_background_photo_clear";
    if (!name.empty() && backgroundExtra &&
        (root.has<afterhours::text_input::HasTextInputState>() ||
         root.has<afterhours::text_input::HasTextAreaState>())) {
        if (!afterhours::ui::is_disabled(root)) {
            out.push_back({row, name, true});
            ids.push_back({name, focusable_field(root)});
        }
        return;  // a field's innards aren't stops of their own
    }
    if (!name.empty() && backgroundExtra &&
        root.has<afterhours::ui::HasClickListener>() &&
        syntheticAnchors_.count(root.id) == 0) {
        if (!afterhours::ui::is_disabled(root)) {
            out.push_back({row, name, false});
            ids.push_back({name, root.id});
        }
        return;  // nor are a button's keycaps
    }
    if (!root.has<afterhours::ui::UIComponent>()) return;
    // Children can change under the walk only if something draws, and
    // nothing here does; the copy keeps that from being a promise.
    const std::vector<afterhours::EntityID> children =
        root.get<afterhours::ui::UIComponent>().children;
    for (const afterhours::EntityID child : children) {
        auto opt = afterhours::ui::UICollectionHolder::getEntityForID(child);
        if (opt.valid()) collect_controls(**opt, row, out, ids);
    }
}

void SettingsSystem::render_nav(UIContext<InputAction>& ctx, Entity& parent,
                AppComponent& app, cat::Pane selected, float navW,
                float bodyH, bool rail, const cat::Focus& focus,
                bool hosted) {
    auto columnCfg = hanabi::ui::built_config(ComponentConfig{}
            .with_size(ComponentSize{pixels(navW),
                                     hosted && bodyH <= 0.0f ? children() : pixels(bodyH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_padding(Padding{.top = pixels(rail ? 8.0f : 0.0f), .bottom = pixels(12)})
            .with_custom_background(theme::chrome::sidebar())
            .with_roundness(0.0f)
            .with_debug_name(hosted ? "sb_settings_nav" : "settings_nav"));
    if (!hosted || bodyH > 0.0f) columnCfg.with_overflow(Overflow::Scroll, Axis::Y);
    auto col = div(ctx, mk(parent, hosted ? 61 : 1), columnCfg);
    int id = 1; cat::Group heading = cat::Group::App; bool first = true;
    afterhours::EntityID revealRow = -1; int listedAt = -1;
    for (size_t i = 0; i < cat::kPanes.size(); ++i) {
        const cat::PaneInfo& info = cat::kPanes[i];
        if (!info.listed) continue;
        ++listedAt;
        if (!rail && (first || info.group != heading)) {
            heading = info.group; first = false;
            div(ctx, mk(col.ent(), id++), ComponentConfig{}
                    .with_label(cat::group_heading(info.group))
                    .with_size(ComponentSize{pixels(navW - 16.0f), pixels(kNavGroupH)})
                    .with_margin(Margin{.top = pixels(listedAt == 0 ? 2.0f : 10.0f),
                                        .bottom = pixels(2), .left = pixels(8)})
                    .with_align_items(AlignItems::Center).with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::MD)
                    .with_font_weight(theme::type::EMPHASIS)
                    .with_alignment(TextAlignment::Left).with_roundness(0.0f)
                    .with_debug_name(std::string("settings_navgrp_") + cat::group_heading(info.group)));
        }
        const bool isSelected = info.pane == selected;
        const bool isFocused = focus.zone == cat::Zone::Nav && focus.index == listedAt;
        const theme::Color rowSurface = theme::chrome::sidebar();
        const theme::Color rowInk = isSelected ? theme::text_primary() : theme::text_secondary();
        const std::string rowText = info.label;
        const std::string rowIcon = info.icon;
        auto cfg = hanabi::ui::built_config(ComponentConfig{}

                .with_size(ComponentSize{pixels(rail ? 30.0f : navW - 12.0f),
                                         pixels(rail ? 26.0f : kNavRowH)})
                .with_margin(Margin{.bottom = pixels(2), .left = pixels(6.0f)})
                .with_custom_background(isSelected ? theme::chrome::selected_on(rowSurface)
                               : (isFocused ? theme::row_hover_on(rowSurface) : rowSurface))
                .with_custom_hover_bg(isSelected ? theme::chrome::selected_on(rowSurface)
                                          : theme::row_hover_on(rowSurface))
                .with_custom_text_color(rowInk).with_font_size(theme::type::MD)
                .with_alignment(TextAlignment::Left).with_align_items(AlignItems::Center)
                .with_flex_direction(FlexDirection::Row).with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{})
                .with_on_draw_fg([rowIcon, rowInk, rail](RectangleType rc) {
                    if (rail) { hanabi::icons::draw_fg(rowIcon, "", rowInk, 13.0f)(rc); return; }
                    hanabi::icons::draw_fg(rowIcon, "", rowInk, 12.0f, 0.0f, 11.0f)(rc);
                })
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_debug_name((hosted ? std::string("sb_settings_nav_") : std::string("settings_nav_")) + info.slug));
        auto btn = button(ctx, mk(col.ent(), id++), cfg);
        if (!rail)
            div(ctx, mk(btn.ent(), 1), ComponentConfig{}
                    .with_label(rowText)
                    .with_size(ComponentSize{pixels(navW - 12.0f - 36.0f), pixels(kNavRowH)})
                    .with_margin(Margin{.left = pixels(36)})
                    .with_align_items(AlignItems::Center).with_transparent_bg()
                    .with_custom_text_color(rowInk).with_font_size(theme::type::MD)
                    .with_font_weight(isSelected ? theme::type::EMPHASIS : theme::type::REGULAR)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis).with_roundness(0.0f)
                    .with_ignore_pointer_events()
                    .with_debug_name(std::string("settings_nav_label_") + info.slug));
        if (isFocused) focusAnchor_ = btn.ent().id;
        if (isFocused || (isSelected && focus.zone != cat::Zone::Nav)) revealRow = btn.ent().id;
        hanabi::a11y::set_name(btn.ent(), std::string(info.label) + (isSelected ? ", selected" : ""));
        if (btn) {
            select_pane(app, info.pane);
            if (hosted) {
                app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
                app.requestOpenTabKeep = true;
            }
        }
    }
    if (bodyH > 0.0f && revealRow >= 0) reveal_in(col.ent(), revealRow, bodyH);
}

void SettingsSystem::render_results(UIContext<InputAction>& ctx, Entity& parent,
                    AppComponent& app, const std::vector<cat::Hit>& hits,
                    float navW, float bodyH, const cat::Focus& focus) {
    auto col = div(ctx, mk(parent, 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(navW), pixels(bodyH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_overflow(Overflow::Scroll, Axis::Y)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("settings_results"));

    if (hits.empty()) {
        div(ctx, mk(col.ent(), 1),
            ComponentConfig{}
                .with_label("No settings match \xe2\x80\x9c" + app.settingsQuery + "\xe2\x80\x9d")
                .with_size(ComponentSize{pixels(std::max(60.0f,navW-20.0f)), pixels(30)})
                .with_margin(Margin{.top = pixels(12), .left = pixels(10)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("settings_results_empty"));
        return;
    }

    for (size_t i = 0; i < hits.size(); ++i) {
        const cat::Hit& hit = hits[i];
        const bool isFocused = focus.zone == cat::Zone::Nav &&
                               focus.index == static_cast<int>(i);
        auto cfg =
            hanabi::surface::option_row(std::max(60.0f,navW-12.0f), kResultRowH,
                                        isFocused, 11)
                .with_margin(Margin{.top = pixels(i == 0 ? 6 : 2),
                                    .left = pixels(4)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(3), .left = pixels(8),
                                      .bottom = pixels(3),
                                      .right = pixels(6)})
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_debug_name("settings_result_" + std::to_string(i));
        auto res = div(ctx, mk(col.ent(), 100 + static_cast<int>(i)), cfg);
        res.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        const bool clicked =
            res.ent().get<afterhours::ui::HasClickListener>().down;
        hanabi::a11y::set_name(res.ent(),
                               std::string(hit.title()) + ", in " +
                                   cat::pane_info(hit.pane()).label);

        div(ctx, mk(res.ent(), 1),
            ComponentConfig{}
                .with_label(hit.title())
                .with_size(ComponentSize{pixels(std::max(40.0f,navW-28.0f)),
                                         pixels(17)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_render_layer(11)
                .with_debug_name("settings_result_title_" +
                                 std::to_string(i)));
        div(ctx, mk(res.ent(), 2),
            ComponentConfig{}
                .with_label(std::string(cat::pane_info(hit.pane()).label) + "  \xc2\xb7  " +
                            (hit.gap != nullptr ? cat::badge_label(hit.gap->badge)
                                                : cat::origin_mark(hit.row->origin)))
                .with_size(ComponentSize{pixels(std::max(40.0f,navW-28.0f)),
                                         pixels(15)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::XS)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_render_layer(11)
                .with_debug_name("settings_result_pane_" +
                                 std::to_string(i)));
        if (clicked) {
            reveal(app, hit);
            return;
        }
    }
}

void SettingsSystem::render_pane_column(UIContext<InputAction>& ctx, Entity& parent,
                        AppComponent& app, cat::Pane pane,
                        const std::vector<const cat::Row*>& rows,
                        float colW, float bodyH, const cat::Focus& focus,
                        bool searching) {
    // 20pt from each pane edge, capped and centred. The scrollbar
    // sits inside the right 20 in the reference's captures.
    const float inset = colW < 300.0f ? 12.0f : FormMetrics::paneInset;
    const float avail = std::max(70.0f, colW - inset * 2.0f);
    const float inner = std::min(avail, FormMetrics::formMaxW);
    const float sideGap = inset + std::max(0.0f, (avail - inner) * 0.5f);
    auto col = div(ctx, mk(parent, 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW), pixels(bodyH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_overflow(Overflow::Scroll, Axis::Y)
            .with_padding(Padding{.top = pixels(0),
                                  .left = pixels(sideGap),
                                  .bottom = pixels(kPaneFoot)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("settings_pane_scroll"));
    Entity& p = col.ent();
    // Each pane keeps its own place, across a switch of pane and a trip
    // to another tab (ui/scroll_memory.h, afterhours_gaps.md #163).
    keep_scroll_place(col.ent(), paneScroll_, static_cast<int>(pane));

    const cat::PaneInfo& info = cat::pane_info(pane);
    // The pane names itself in every host. An older capture had the
    // sidebar's lit row doing that job, but the reference's December
    // tab draws "General" over its cards at 16 semibold, 14 above and
    // 2 below, with no summary under it and no rule.
    div(ctx, mk(p, 1),
        ComponentConfig{}
            .with_label(info.label)
            .with_size(ComponentSize{pixels(inner), pixels(20)})
            .with_margin(Margin{.top = pixels(14), .bottom = pixels(2)})
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::HEADING)
            .with_font_weight(afterhours::colors::FontWeight::SemiBold)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("settings_pane_title"));

    // The stops this pane contributes, built as it draws and walked by
    // the next frame's keyboard (ContentStop in the header). A snapshot
    // of a parent's children before and after a renderer is how a row's
    // loose controls are found without any renderer registering itself.
    std::vector<ContentStop> built;
    std::vector<std::pair<std::string, afterhours::EntityID>> builtIds;
    const auto children_of = [](Entity& e) {
        return e.has<afterhours::ui::UIComponent>()
                   ? e.get<afterhours::ui::UIComponent>().children
                   : std::vector<afterhours::EntityID>{};
    };
    const auto collect_new = [&](Entity& parent,
                                 const std::vector<afterhours::EntityID>& before,
                                 const std::string& row,
                                 std::vector<ContentStop>& out) {
        for (const afterhours::EntityID child : children_of(parent)) {
            if (std::find(before.begin(), before.end(), child) != before.end())
                continue;
            auto opt = afterhours::ui::UICollectionHolder::getEntityForID(child);
            if (opt.valid()) collect_controls(**opt, row, out, builtIds);
        }
    };
    if (pane == cat::Pane::Notifications) {
        const auto before = children_of(p);
        render_notification_blocking(ctx, p, inner);
        collect_new(p, before, "", built);
    }
    render_origin_legend(ctx, p, pane, inner);
    const std::vector<ContentStop> walking = content_stops(pane, rows);

    // One card per section, title outside and above it.
    constexpr float kCardPad = FormMetrics::cardPad;
    constexpr float kCardRadius = FormMetrics::cardRadius;
    constexpr float kSectionTitleH = FormMetrics::sectionTitleH;
    active_col_w_ = inner - kCardPad * 2.0f;
    int cardId = 7;
    std::string openSection;
    Entity* cardEnt = nullptr;
    for (size_t i = 0; i < rows.size(); ++i) {
        const cat::Row& row = *rows[i];
        const std::string section = row.section;
        if (cardEnt == nullptr || section != openSection) {
            openSection = section;
            if (!section.empty()) {
                auto heading = div(ctx, mk(p, cardId++),
                    section_heading(ComponentConfig{}
                        .with_label(section)
                        .with_size(ComponentSize{pixels(inner), pixels(kSectionTitleH)})
                        .with_margin(Margin{.top = pixels(FormMetrics::sectionTop),
                                            .bottom = pixels(FormMetrics::sectionBottom),
                                            .left = pixels(kCardPad)})
                        .with_debug_name("settings_section_" + slug(section))));
                // A heading to a screen reader, as the reference's
                // Section title is.
                hanabi::a11y::set_name(heading.ent(), section,
                                       hanabi::a11y::Role::Heading);
            }
            auto card = div(ctx, mk(p, cardId++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(inner), children()})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_padding(Padding{.right = pixels(kCardPad),
                                          .left = pixels(kCardPad)})
                    .with_custom_background(card_color())
                    .with_corner_radius(kCardRadius)
                    .with_debug_name(section.empty()
                                         ? std::string("settings_card")
                                         : "settings_card_" + slug(section)));
            cardEnt = &card.ent();
            cardRowAt_ = 0;
            formRuled_ = false;
        }
        const ContentStop* stop =
            !searching && focus.zone == cat::Zone::Content &&
                    focus.index < static_cast<int>(walking.size())
                ? &walking[static_cast<size_t>(focus.index)]
                : nullptr;
        const bool isFocused = stop != nullptr && stop->row == row.id &&
                               stop->control.empty();
        const bool activate = pendingActivate_ == row.id;
        const auto before = children_of(*cardEnt);
        render_row(ctx, *cardEnt, app, row, isFocused, activate);
        bool keepRow = false;
        if (row_controls_are_stops(row.id, keepRow)) {
            std::vector<ContentStop> loose;
            collect_new(*cardEnt, before, row.id, loose);
            if (keepRow || loose.empty())
                built.push_back({row.id, "", false});
            for (ContentStop& control : loose) built.push_back(std::move(control));
        } else {
            built.push_back({row.id, "", false});
        }
    }
    pendingActivate_.clear();
    {
        const auto before = children_of(p);
        render_pane_extras(ctx, p, app, pane);
        collect_new(p, before, "", built);
    }
    contentStops_ = built;
    contentStopsPane_ = cat::pane_info(pane).slug;
    if (revealFocusPending_) {
        revealFocusPending_ = false;
        for (size_t i = 0; i < built.size(); ++i)
            if (built[i].row == app.settingsRevealRow) {
                app.settingsFocusZone = static_cast<int>(cat::Zone::Content);
                app.settingsFocusIndex = static_cast<int>(i);
                break;
            }
    }
    // The loose control the keyboard is on takes the anchor a grouped
    // row would have set for itself, and a Space the keyboard left
    // pending presses it now that it exists.
    if (!searching &&
        app.settingsFocusZone == static_cast<int>(cat::Zone::Content) &&
        app.settingsFocusIndex < static_cast<int>(built.size())) {
        const ContentStop& stop =
            built[static_cast<size_t>(app.settingsFocusIndex)];
        if (!stop.control.empty())
            for (const auto& [name, id] : builtIds)
                if (name == stop.control) focusAnchor_ = id;
    }
    if (!pendingControlPress_.empty()) {
        for (const auto& [name, id] : builtIds) {
            if (name != pendingControlPress_) continue;
            app.pendingButtonPress = static_cast<long long>(id);
            break;
        }
        pendingControlPress_.clear();
    }
    render_gap_note(ctx, p, app, pane, inner);
    active_col_w_ = 0.0f;
    if (app.settingsRevealFrames > 0)
        scroll_reveal_into_view(col.ent(), bodyH);
}

void SettingsSystem::render_origin_legend(UIContext<InputAction>& ctx, Entity& parent,
                          cat::Pane pane, float inner) {
    const auto origins = cat::origins_in(pane);
    if (origins.empty()) return;
    auto card = div(ctx, mk(parent, 5),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(inner), pixels(36)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.right = pixels(10), .left = pixels(10)})
            .with_margin(Margin{.top = pixels(20)})
            .with_custom_background(card_color())
            .with_corner_radius(FormMetrics::cardRadius)
            .with_debug_name("settings_origin_legend"));
    int k = 1;
    for (const cat::Origin o : origins) {
        const std::string text = cat::origin_mark(o);
        div(ctx, mk(card.ent(), k++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(14), pixels(14)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([o](RectangleType rc) { draw_origin_mark(rc, o); })
                .with_debug_name("settings_origin_mark_" +
                                 std::to_string(static_cast<int>(o))));
        div(ctx, mk(card.ent(), k++),
            ComponentConfig{}
                .with_label(text)
                .with_size(ComponentSize{
                    pixels(std::ceil(theme::text_px(text.c_str(), theme::type::XS)) + 12.0f),
                    pixels(14)})
                .with_margin(Margin{.left = pixels(4), .right = pixels(12)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::XS)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("settings_origin_capsule_" +
                                 std::to_string(static_cast<int>(o))));
    }
}

void SettingsSystem::render_gap_note(UIContext<InputAction>& ctx, Entity& parent,
                     AppComponent& app, cat::Pane pane, float inner) {
    const auto gaps = cat::gaps_in(pane);
    if (gaps.empty()) return;
    div(ctx, mk(parent, 950),
        ComponentConfig{}
            .with_label("Not yet")
            .with_size(ComponentSize{pixels(inner), pixels(14)})
            .with_margin(Margin{.top = pixels(30), .bottom = pixels(4),
                                .left = pixels(10)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::XS)
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("settings_gap_heading"));
    int id = 951;
    for (const cat::Gap* g : gaps) {
        const bool revealed = app.settingsRevealRow == g->id;
        auto row = div(ctx, mk(parent, id++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(inner), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(3), .left = pixels(10),
                                      .bottom = pixels(3), .right = pixels(10)})
                .with_custom_background(revealed ? theme::hover_bg()
                                                 : theme::Color{0,0,0,0})
                .with_corner_radius(6.0f)
                .with_debug_name(std::string("settings_gap_") + g->id));
        if (revealed) focusAnchor_ = row.ent().id;
        hanabi::a11y::set_name(row.ent(),
                               std::string(g->title) + ". " + g->detail);
        auto titleRow = div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(inner - 20.0f), pixels(15)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::SpaceBetween)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(std::string("settings_gap_title_") + g->id));
        const std::string badge = cat::badge_label(g->badge);
        const float badgeW =
            std::ceil(theme::text_px(badge.c_str(), theme::type::XS)) + 14.0f;
        div(ctx, mk(titleRow.ent(), 1),
            ComponentConfig{}
                .with_label(g->title)
                .with_size(ComponentSize{pixels(std::max(40.0f,inner - 28.0f - badgeW)), pixels(15)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::XS)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(std::string("settings_gap_name_") + g->id));
        div(ctx, mk(titleRow.ent(), 2),
            ComponentConfig{}
                .with_label(badge)
                .with_size(ComponentSize{pixels(badgeW), pixels(16)})
                .with_custom_background(card_color())
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::XS)
                .with_alignment(TextAlignment::Center)
                .with_corner_radius(8.0f)
                .with_debug_name(std::string("settings_gap_badge_") + g->id));
        const float held = active_col_w_;
        active_col_w_ = inner - 20.0f;
        gap_line(ctx, row.ent(), 2, g->detail,
                  std::string("settings_gap_detail_") + g->id);
        active_col_w_ = held;
    }
}

void SettingsSystem::render_row(UIContext<InputAction>& ctx, Entity& parent,
                AppComponent& app, const cat::Row& row, bool focused,
                bool activate) {
    if (cardRowAt_ > 0)
        div(ctx, mk(parent, 9000 + cardRowAt_),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(1)})
                .with_custom_background(theme::over_opacity(theme::text_secondary(), card_color(), 0.10))
                .with_roundness(0.0f)
                .with_debug_name("settings_row_rule_" + std::to_string(cardRowAt_)));
    ++cardRowAt_;
    pendingRowLine_ = nullptr;
    rowFocused_ = focused;
    rowOrigin_ = row.origin;
    rowActivate_ = activate;
    revealRow_ = app.settingsRevealRow == row.id;
    rowTitle_ = row.title;
    rowCatalogAt_ = static_cast<int>(&row - cat::kRows.data());
    const std::string_view id = row.id;

    if (id == "send_key") render_send_key_row(ctx, parent, app);
    else if (id == "new_line") render_new_line_row(ctx, parent, app);
    else if (id == "open_at_login") render_open_at_login_row(ctx, parent, app);
    else if (id == "restore_tabs") render_restore_tabs_row(ctx, parent, app);
    else if (id == "confirm_quit") render_confirm_quit_row(ctx, parent, app);
    else if (id == "native_diffs") render_native_diffs_row(ctx, parent, app);
    else if (id == "open_items_in") render_open_items_row(ctx, parent, app);
    else if (id == "timestamps") render_timestamps_row(ctx, parent, app);
    else if (id == "bare_replies")
        render_notify_kind_row(ctx, parent, "Agent replies without bubbles",
                               "settings_bare_replies", Settings::get().get_bare_replies(),
                               [](bool v) { Settings::get().set_bare_replies(v); });
    else if (id == "escape_stops") render_escape_stops_row(ctx, parent, app);
    else if (id == "apply_mode") render_apply_mode_row(ctx, parent, app);
    else if (id == "inbox_triage") render_inbox_triage_row(ctx, parent, app);
    else if (id == "sort_order") render_sort_order_row(ctx, parent, app);
    else if (id == "group_by") render_group_by_row(ctx, parent, app);
    else if (id == "only_ungrouped") render_only_ungrouped_row(ctx, parent, app);
    else if (id == "station_layout") render_station_layout_row(ctx, parent, app);
    else if (id == "theme_rotate") render_theme_rotate_row(ctx, parent, app);
    else if (id == "transcript_width") render_transcript_width_row(ctx, parent, app);
    else if (id == "context_detail") render_context_detail_row(ctx, parent, app);
    else if (id == "disclosure_chips") render_disclosure_chips_row(ctx, parent, app);
    else if (id == "font") render_font_row(ctx, parent, app);
    else if (id == "font_weight") render_font_weight_row(ctx, parent, app);
    else if (id == "line_spacing") render_line_spacing_row(ctx, parent, app);
    else if (id == "text_size") render_text_size_row(ctx, parent, app);
    else if (id == "icon_set") render_icon_set_row(ctx, parent, app);
    else if (id == "palette") render_palette_row(ctx, parent, app);
    else if (id == "user_font") render_user_font_row(ctx, parent, app);
    else if (id == "user_text_size") render_side_size_row(ctx, parent, app, true);
    else if (id == "assistant_text_size") render_side_size_row(ctx, parent, app, false);
    else if (id == "assistant_font")
        render_assistant_font_row(ctx, parent, app);
    else if (id == "user_font_weight") render_side_weight_row(ctx, parent, app, true);
    else if (id == "assistant_font_weight") render_side_weight_row(ctx, parent, app, false);
    else if (id == "code_font") render_code_font_row(ctx, parent, app);
    else if (id == "code_font_size") render_code_size_row(ctx, parent, app);
    else if (id == "minimap_marks")
        render_minimap_marks_row(ctx, parent, app);
    else if (id == "accent") render_accent_row(ctx, parent, app);
    else if (id == "highlight") render_highlight_row(ctx, parent, app);
    else if (id == "thread_colours")
        render_notify_kind_row(ctx, parent, "Thread colours",
                               "settings_thread_colours", Settings::get().get_thread_colours(),
                               [](bool v) { Settings::get().set_thread_colours(v); });
    else if (id == "needs_you_first")
        render_notify_kind_row(ctx, parent, "Needs you first",
                               "settings_needs_you_first", Settings::get().get_needs_you_first(),
                               [](bool v) { Settings::get().set_needs_you_first(v); });
    else if (id == "search_content")
        render_notify_kind_row(ctx, parent, "Search message content",
                               "settings_search_content", Settings::get().get_search_content(),
                               [](bool v) { Settings::get().set_search_content(v); });
    else if (id == "search_subagents")
        render_notify_kind_row(ctx, parent, "Include sub-agents",
                               "settings_search_subagents", Settings::get().get_search_include_subagents(),
                               [](bool v) { Settings::get().set_search_include_subagents(v); });
    else if (id == "search_archived")
        render_notify_kind_row(ctx, parent, "Archived chats in Cmd+K",
                               "settings_search_archived", Settings::get().get_search_include_archived(),
                               [](bool v) { Settings::get().set_search_include_archived(v); });
    else if (id == "search_settings")
        render_notify_kind_row(ctx, parent, "Include settings",
                               "settings_search_settings", Settings::get().get_search_include_settings(),
                               [](bool v) { Settings::get().set_search_include_settings(v); });
    else if (id == "search_live")
        render_notify_kind_row(ctx, parent, "Live results",
                               "settings_search_live", Settings::get().get_search_panel_live(),
                               [](bool v) { Settings::get().set_search_panel_live(v); });
    else if (id == "hide_matching") render_hide_matching_row(ctx, parent, app);
    else if (id == "search_index") render_search_index_row(ctx, parent, app);
    else if (id == "message_index_size") render_message_index_size_row(ctx, parent, app);
    else if (id == "show_hidden")
        render_notify_kind_row(ctx, parent, "Show hidden sessions",
                               "settings_show_hidden", Settings::get().get_show_hidden_sessions(),
                               [](bool v) { Settings::get().set_show_hidden_sessions(v); });
    else if (id == "background") render_background_row(ctx, parent, app);
    else if (id == "background_dim") render_background_dim_row(ctx, parent, app);
    else if (id == "reasoning") render_reasoning_row(ctx, parent, app);
    else if (id == "tool_calls_in_chat") render_tool_calls_row(ctx, parent, app);
    else if (id == "response_streaming") render_response_streaming_row(ctx, parent, app);
    else if (id == "fold_background_updates")
        render_notify_kind_row(ctx, parent, "Fold background updates",
                               "settings_fold_background_updates",
                               Settings::get().get_fold_background_updates(),
                               [](bool v) { Settings::get().set_fold_background_updates(v); });
    else if (id == "render_math")
        render_notify_kind_row(ctx, parent, "Render math",
                               "settings_render_math", Settings::get().get_render_math(),
                               [](bool v) { Settings::get().set_render_math(v); });
    else if (id == "open_at_last_message")
        render_notify_kind_row(ctx, parent, "Open threads at your last message",
                               "settings_open_at_last_message",
                               Settings::get().get_open_at_last_message(),
                               [](bool v) { Settings::get().set_open_at_last_message(v); });
    else if (id == "fold_long") render_foldlong_row(ctx, parent, app);
    else if (id == "compress_runs")
        render_notify_kind_row(ctx, parent, "Fold unattended work into one line",
                               "settings_compress_runs", Settings::get().get_compress_runs(),
                               [](bool v) { Settings::get().set_compress_runs(v); });
    else if (id == "date_dividers") render_date_dividers_row(ctx, parent, app);
    else if (id == "subagents") render_subagents_row(ctx, parent, app);
    else if (id == "yap") render_yap_row(ctx, parent, app);
    else if (id == "jump_latest") render_jump_latest_row(ctx, parent, app);
    else if (id == "find_newest") render_find_newest_row(ctx, parent, app);
    else if (id == "auto_name_threads") render_auto_name_threads_row(ctx, parent, app);
    else if (id == "send_chords") render_send_chords_row(ctx, parent, app);
    else if (id == "changed_file_rows") render_changed_file_rows_row(ctx, parent, app);
    else if (id == "diff_cards") render_diff_cards_row(ctx, parent, app);
    else if (id == "diff_layout") render_diff_layout_row(ctx, parent, app);
    else if (id == "diff_hide_whitespace") render_diff_hide_whitespace_row(ctx, parent, app);
    else if (id == "diff_colors") render_diff_colors_row(ctx, parent, app);
    else if (id == "minimap") render_minimap_row(ctx, parent, app);
    else if (id == "quiet_preset") render_quiet_preset_row(ctx, parent, app);
    else if (id == "notify_show") render_notify_show_row(ctx, parent, app);
    else if (id == "spoken_alerts")
        render_notify_kind_row(ctx, parent, "Speak notifications aloud",
                               "settings_spoken_alerts", Settings::get().get_spoken_alerts(),
                               [](bool v) {
                                   Settings::get().set_spoken_alerts(v);
                                   if (v) native_request_focus_permission();
                               });
    else if (id == "spoken_blocked")
        render_notify_kind_row(ctx, parent, "Speak blocked runs",
                               "settings_spoken_blocked", Settings::get().get_spoken_blocked(),
                               [](bool v) { Settings::get().set_spoken_blocked(v); });
    else if (id == "spoken_waiting")
        render_notify_kind_row(ctx, parent, "Speak runs waiting on you",
                               "settings_spoken_waiting", Settings::get().get_spoken_waiting(),
                               [](bool v) { Settings::get().set_spoken_waiting(v); });
    else if (id == "spoken_finished")
        render_notify_kind_row(ctx, parent, "Speak finished runs",
                               "settings_spoken_finished", Settings::get().get_spoken_finished(),
                               [](bool v) { Settings::get().set_spoken_finished(v); });
    else if (id == "run_music")
        render_notify_kind_row(ctx, parent, "Music while a run works",
                               "settings_run_music", Settings::get().get_run_music(),
                               [](bool v) { Settings::get().set_run_music(v); });
    else if (id == "dock_badge")
        render_notify_kind_row(ctx, parent, "Dock badge",
                               "settings_dock_badge", Settings::get().get_dock_badge(),
                               [](bool v) { Settings::get().set_dock_badge(v); });
    else if (id == "menu_bar_counts")
        render_notify_kind_row(ctx, parent,
                               "Show working, needs-you and your next meeting",
                               "settings_menu_bar_counts", Settings::get().get_menu_bar_counts(),
                               [](bool v) { Settings::get().set_menu_bar_counts(v); });
    else if (id == "notify_sound") render_notification_row(ctx, parent, app);
    else if (id == "quiet_hours") render_quiet_hours_row(ctx, parent, app);
    else if (id == "run_chime") render_run_chime_row(ctx, parent, app);
    else if (id == "notify_subagents")
        render_notify_subagents_row(ctx, parent, app);
    else if (id == "notify_finished")
        render_notify_kind_row(ctx, parent, "A run finished", "settings_notify_finished",
                               Settings::get().get_notify_finished(),
                               [](bool v) { Settings::get().set_notify_finished(v); });
    else if (id == "notify_blocked")
        render_notify_kind_row(ctx, parent, "A run is blocked", "settings_notify_blocked",
                               Settings::get().get_notify_blocked(),
                               [](bool v) { Settings::get().set_notify_blocked(v); });
    else if (id == "notify_waiting")
        render_notify_kind_row(ctx, parent, "A run is waiting on you", "settings_notify_waiting",
                               Settings::get().get_notify_waiting(),
                               [](bool v) { Settings::get().set_notify_waiting(v); });
    else if (id == "notify_updates")
        render_notify_kind_row(ctx, parent, "An app update is ready", "settings_notify_updates",
                               Settings::get().get_notify_updates(),
                               [](bool v) { Settings::get().set_notify_updates(v); });
    else if (id == "usage_data") render_usage_data_row(ctx, parent, app);
    else if (id == "disk_usage") render_cache_row(ctx, parent, app);
    else if (id == "disk_cap") render_cache_limit_row(ctx, parent, app);
    else if (id == "export") render_export_row(ctx, parent, app);
    else if (id == "export_prefs") render_export_prefs_row(ctx, parent, app);
    else if (id == "import_prefs") render_import_prefs_row(ctx, parent, app);
    else if (id == "endpoint") render_endpoint_row(ctx, parent, app);
    else if (id == "identity") render_account_row(ctx, parent, app);
    else if (id == "services") render_services_row(ctx, parent, app);
    else if (id == "memory_backend") render_memory_backend_row(ctx, parent, app);
    else if (id == "auto_archive") render_autoarchive_row(ctx, parent, app);
    else if (id == "auto_settle_idle")
        render_notify_kind_row(ctx, parent, "Auto-settle inactive threads",
                               "settings_auto_settle_idle",
                               Settings::get().get_auto_settle_idle(),
                               [](bool v) { Settings::get().set_auto_settle_idle(v); });
    else if (id == "auto_settle_days") render_auto_settle_days_row(ctx, parent, app);
    else if (id == "default_model") render_default_model_row(ctx, parent, app);
    else if (id == "default_effort")
        render_default_effort_row(ctx, parent, app);
    else if (id == "slash_commands")
        render_slash_commands_row(ctx, parent, app);
    else if (id == "templates") render_templates_row(ctx, parent, app);
    else if (id == "memory_files") render_memory_files_row(ctx, parent, app);
    else if (id == "restore_views") render_restore_views_row(ctx, parent, app);
    else if (id == "memory_usage") render_memory_usage_row(ctx, parent, app);
    else if (id == "notifications_permission")
        render_permission_row(ctx, parent, app, 0);
    else if (id == "screen_recording")
        render_permission_row(ctx, parent, app, 1);
    else if (id == "accessibility_permission")
        render_permission_row(ctx, parent, app, 2);
    else if (id == "report_bug") render_report_bug_row(ctx, parent, app);
    else if (id == "autocompact") render_autocompact_row(ctx, parent, app);
    else if (id == "labs_web") render_labs_web_row(ctx, parent, app);
    else if (id == "debug_build") render_debug_build_row(ctx, parent, app);
    else if (id == "debug_gates") render_debug_gates_row(ctx, parent, app);
    else if (id == "preview_tabs")
        render_notify_kind_row(ctx, parent, "preview_tabs",
                               "settings_preview_tabs", Settings::get().get_preview_tabs(),
                               [](bool v) { Settings::get().set_preview_tabs(v); });
    else if (id == "pane_focus_ring")
        render_notify_kind_row(ctx, parent, "pane_focus_ring",
                               "settings_pane_focus_ring", Settings::get().get_pane_focus_ring(),
                               [](bool v) { Settings::get().set_pane_focus_ring(v); });
    else if (id == "chip_subagents")
        render_notify_kind_row(ctx, parent, "chip_subagents",
                               "settings_chip_subagents", Settings::get().get_chip_subagents(),
                               [](bool v) { Settings::get().set_chip_subagents(v); });
    else if (id == "chip_nodes")
        render_notify_kind_row(ctx, parent, "chip_nodes",
                               "settings_chip_nodes", Settings::get().get_chip_nodes(),
                               [](bool v) { Settings::get().set_chip_nodes(v); });
    else if (id == "chip_model")
        render_notify_kind_row(ctx, parent, "chip_model",
                               "settings_chip_model", Settings::get().get_chip_model(),
                               [](bool v) { Settings::get().set_chip_model(v); });
    else if (id == "chip_context")
        render_notify_kind_row(ctx, parent, "chip_context",
                               "settings_chip_context", Settings::get().get_chip_context(),
                               [](bool v) { Settings::get().set_chip_context(v); });
    else if (id == "chip_skills")
        render_notify_kind_row(ctx, parent, "chip_skills",
                               "settings_chip_skills", Settings::get().get_chip_skills(),
                               [](bool v) { Settings::get().set_chip_skills(v); });
    else if (id == "chip_changes")
        render_notify_kind_row(ctx, parent, "chip_changes",
                               "settings_chip_changes", Settings::get().get_chip_changes(),
                               [](bool v) { Settings::get().set_chip_changes(v); });
    else if (id == "chip_plan")
        render_notify_kind_row(ctx, parent, "chip_plan",
                               "settings_chip_plan", Settings::get().get_chip_plan(),
                               [](bool v) { Settings::get().set_chip_plan(v); });
    else if (id == "thinking_open_by_default")
        render_notify_kind_row(ctx, parent, "thinking_open_by_default",
                               "settings_thinking_open_by_default", Settings::get().get_thinking_open_by_default(),
                               [](bool v) { Settings::get().set_thinking_open_by_default(v); });
    else if (id == "deliveries_open_by_default")
        render_notify_kind_row(ctx, parent, "deliveries_open_by_default",
                               "settings_deliveries_open_by_default", Settings::get().get_deliveries_open_by_default(),
                               [](bool v) { Settings::get().set_deliveries_open_by_default(v); });
    else if (id == "load_earlier_automatically")
        render_notify_kind_row(ctx, parent, "load_earlier_automatically",
                               "settings_load_earlier_automatically", Settings::get().get_load_earlier_automatically(),
                               [](bool v) { Settings::get().set_load_earlier_automatically(v); });
    else if (id == "mark_status")
        render_notify_kind_row(ctx, parent, "mark_status",
                               "settings_mark_status", Settings::get().get_mark_status(),
                               [](bool v) { Settings::get().set_mark_status(v); });
    else if (id == "mark_pin")
        render_notify_kind_row(ctx, parent, "mark_pin",
                               "settings_mark_pin", Settings::get().get_mark_pin(),
                               [](bool v) { Settings::get().set_mark_pin(v); });
    else if (id == "mark_subagent_total")
        render_notify_kind_row(ctx, parent, "mark_subagent_total",
                               "settings_mark_subagent_total", Settings::get().get_mark_subagent_total(),
                               [](bool v) { Settings::get().set_mark_subagent_total(v); });
    else if (id == "mark_working_subagents")
        render_notify_kind_row(ctx, parent, "mark_working_subagents",
                               "settings_mark_working_subagents", Settings::get().get_mark_working_subagents(),
                               [](bool v) { Settings::get().set_mark_working_subagents(v); });
    else if (id == "mark_last_updated")
        render_notify_kind_row(ctx, parent, "mark_last_updated",
                               "settings_mark_last_updated", Settings::get().get_mark_last_updated(),
                               [](bool v) { Settings::get().set_mark_last_updated(v); });
    else if (id == "mark_muted_bell")
        render_notify_kind_row(ctx, parent, "mark_muted_bell",
                               "settings_mark_muted_bell", Settings::get().get_mark_muted_bell(),
                               [](bool v) { Settings::get().set_mark_muted_bell(v); });
    else if (id == "mark_archive")
        render_notify_kind_row(ctx, parent, "mark_archive",
                               "settings_mark_archive", Settings::get().get_mark_archive(),
                               [](bool v) { Settings::get().set_mark_archive(v); });
    else if (id == "spotlight_indexing")
        render_notify_kind_row(ctx, parent, "spotlight_indexing",
                               "settings_spotlight_indexing", Settings::get().get_spotlight_indexing(),
                               [](bool v) { Settings::get().set_spotlight_indexing(v); });
    else if (id == "tasks_in_companion")
        render_notify_kind_row(ctx, parent, "tasks_in_companion",
                               "settings_tasks_in_companion", Settings::get().get_tasks_in_companion(),
                               [](bool v) { Settings::get().set_tasks_in_companion(v); });
    else if (id == "node_picker_kinds")
        render_notify_kind_row(ctx, parent, "node_picker_kinds",
                               "settings_node_picker_kinds", Settings::get().get_node_picker_kinds(),
                               [](bool v) { Settings::get().set_node_picker_kinds(v); });
    else if (id == "element_table_tools")
        render_notify_kind_row(ctx, parent, "element_table_tools",
                               "settings_element_table_tools", Settings::get().get_element_table_tools(),
                               [](bool v) { Settings::get().set_element_table_tools(v); });
    else if (id == "pinch_pane_zoom")
        render_notify_kind_row(ctx, parent, "pinch_pane_zoom",
                               "settings_pinch_pane_zoom", Settings::get().get_pinch_pane_zoom(),
                               [](bool v) { Settings::get().set_pinch_pane_zoom(v); });
    else if (id == "double_click_tab_handle_zoom")
        render_notify_kind_row(ctx, parent, "double_click_tab_handle_zoom",
                               "settings_double_click_tab_handle_zoom",
                               Settings::get().get_double_click_tab_handle_zoom(),
                               [](bool v) { Settings::get().set_double_click_tab_handle_zoom(v); });
    else if (id == "pin_prompt_at_top")
        render_notify_kind_row(ctx, parent, "pin_prompt_at_top",
                               "settings_pin_prompt_at_top", Settings::get().get_pin_prompt_at_top(),
                               [](bool v) { Settings::get().set_pin_prompt_at_top(v); });
    else if (id == "broadcast_mode")
        render_notify_kind_row(ctx, parent, "broadcast_mode",
                               "settings_broadcast_mode", Settings::get().get_broadcast_mode(),
                               [](bool v) { Settings::get().set_broadcast_mode(v); });
    else if (id == "pane_ring_strength") render_ring_strength_row(ctx, parent, app);
    else if (id == "transcript_cache_threads") render_cache_count_row(ctx, parent, app, true);
    else if (id == "transcript_cache_messages") render_cache_count_row(ctx, parent, app, false);
    else if (id == "version") render_version_row(ctx, parent, app);

    // The help sentence as its own row, where a switch needs one to be
    // understood. Kept beside the dispatch rather than in each renderer
    // so a row cannot quietly lose its explanation in a refactor.
    const char* help = "";
    if (id == "compress_runs")
        help = "Questions, approvals and messages are never folded.";
    else if (id == "open_at_login")
        help = native_login_item_status() == 0
                   ? "The bundled app can hold a login item; this copy can't."
               : native_login_item_status() == 3
                   ? "macOS needs your approval in Login Items."
                   : "Read from macOS, not from a stored switch.";
    else if (id == "restore_tabs") help = "Unsent drafts come back too.";
    else if (id == "confirm_quit") help = "Quit from a menu never asks.";
    else if (id == "notify_sound")
        help = "Right-click a chat to set its own sound.";
    else if (id == "spoken_alerts")
        help = "Silent during Focus. Sensitive threads: kind only.";
    else if (id == "run_music") help = "Foreground only.";
    else if (id == "dock_badge")
        help = "Counts blocked, waiting and failed threads.";
    else if (id == "sort_order") help = "Newest first stays on this Mac.";
    else if (id == "usage_data")
        help = "Chime, finished banner and sidebar sort only.";
    else if (id == "send_chords")
        help = "Command-Shift-Return swaps Steer and Queue; "
               "Command-Option-Return sends now.";
    else if (id == "escape_stops") help = "Off, Esc clears the composer.";
    else if (id == "native_diffs") help = "Off, diffs open in your browser.";
    else if (id == "jump_latest") help = "Only if you left at the bottom.";
    else if (id == "tool_calls_in_chat")
        help = "Approvals, questions and errors always show.";
    else if (id == "fold_background_updates")
        help = "Short sub-agent updates, once a newer reply replaces them.";
    else if (id == "render_math") help = "Off, equations keep their source.";
    else if (id == "pin_prompt_at_top")
        help = "The prompt for the turn you're reading, once it scrolls away. Press it to go back.";
    else if (id == "broadcast_mode")
        help = "Emails and IP addresses mask on screen. Copy and sends don't change.";
    else if (id == "apply_mode") help = "Interrupt ends the current run.";
    else if (id == "preview_tabs")
        help = "Opening a conversation again makes its tab permanent.";
    else if (id == "double_click_tab_handle_zoom")
        help = "Double-click again to step back out.";
    else if (id == "pinch_pane_zoom")
        help = "One level a pinch; Escape steps out too.";
    else if (id == "chip_plan") help = "Hidden chips keep their last choice.";
    else if (id == "deliveries_open_by_default")
        help = "Applies to conversations you open next.";
    else if (id == "spotlight_indexing")
        help = "Titles and dates only. Turning it off clears the index.";
    if (*help != 0)
        help_line(ctx, parent, 9200 + cardRowAt_, help,
                  std::string("settings_help_") + std::string(id));

    // A row whose renderer anchors nothing (templates, a readout) still
    // has to be revealable, so its title line stands in.
    if (rowFocused_ && focusAnchor_ == 0 && rowLine_ != nullptr)
        focusAnchor_ = rowLine_->id;
    rowLine_ = nullptr;
    rowFocused_ = false;
    rowActivate_ = false;
    revealRow_ = false;
    rowTitle_.clear();
    rowOrigin_ = cat::Origin::Device;
}

void SettingsSystem::render_global_rows(UIContext<InputAction>& ctx, Entity& outer,
                        AppComponent& app) {
    int id = 860;
    Entity& parent = form_card(ctx, outer, 850, "Global");
    for (const auto& item : hanabi::globals::kDefinitions) {
        form_rule(ctx, parent, id + 400);
        const bool on = Settings::get().get_global_enabled(item.slot);
        const bool armed =
            app.globalRecording == static_cast<int>(item.slot);
        auto row = div(ctx, mk(parent, id++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(FormMetrics::rowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(std::string("settings_global_row_") +
                                 std::string(item.key)));
        div(ctx, mk(row.ent(), 1),
            ComponentConfig(item.title)
                .with_size(ComponentSize{pixels(chord_label_w(110.0f)),
                                         pixels(22)})
                .with_transparent_bg()
                .with_custom_text_color(on ? theme::text_primary()
                                           : theme::text_faint())
                .with_font_size(form_body_px())
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(std::string("settings_global_label_") +
                                 std::string(item.key)));

        const std::string chord =
            armed ? "Press shortcut..."
                  : hanabi::shortcuts::display(
                        Settings::get().get_global_shortcut(item.slot));
        const bool caps =
            on && !armed && !hanabi::keycaps::split(chord).empty();
        auto recorder = button(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(caps ? "" : on ? chord : "Off")
                .with_size(ComponentSize{pixels(110), pixels(26)})
                .with_margin(Margin{.right = pixels(8)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(6)})
                // The padding pushes the keycaps; the label the other
                // state draws needs the same 6pt as an inset.
                .with_text_inset(6.0f, afterhours::ui::kTextInset)
                .with_custom_background(armed ? theme::selected_bg()
                                              : theme::over_opacity(theme::Color{0,0,0,255}, card_color(), 0.18))
                .with_custom_hover_bg(
                    theme::hover_over(theme::over_opacity(theme::Color{0,0,0,255}, card_color(), 0.18)))
                .with_border(armed ? theme::accent() : theme::Color{0,0,0,0}, pixels(1.0f))
                .with_custom_text_color(on ? theme::text_secondary()
                                           : theme::text_faint())
                .with_font_size(form_body_px())
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_debug_name(std::string("settings_global_record_") +
                                 std::string(item.key)));
        if (caps)
            keycap_row::render(ctx, recorder.ent(), 1, chord,
                               std::string("settings_global_keys_") +
                                   std::string(item.key),
                               true);
        if (recorder && on) {
            app.globalRecording = static_cast<int>(item.slot);
            app.shortcutRecording = -1;
            app.globalMessage.clear();
            ctx.set_focus(recorder.ent().id);
        }

        const bool toggle = switch_button(ctx, row.ent(), 3, on, std::string("settings_global_switch_") +
                                 std::string(item.key), std::string(item.title));
        if (toggle) {
            Settings::get().set_global_enabled(item.slot, !on);
            if (armed) app.globalRecording = -1;
            apply_globals_or_revert(app, item.slot);
        }

        if (!app.globalMessage.empty() && armed)
            help_line(ctx, parent, id++, app.globalMessage,
                      std::string("settings_global_note_") + std::string(item.key));
    }
    render_capture_hotkey_row(ctx, parent, app, id);
    if (app.globalRecording >= 0) capture_global(app);
}

void SettingsSystem::render_capture_hotkey_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app, int& id) {
    namespace sc = hanabi::screen_capture;
    const bool on = Settings::get().get_capture_hotkey_enabled();
    form_rule(ctx, parent, id + 400);
    // Drawn like the global rows above it: label, the chord, the switch.
    auto row = div(ctx, mk(parent, id++),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(content_w()), pixels(FormMetrics::rowH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("settings_capture_row"));
    div(ctx, mk(row.ent(), 1),
        ComponentConfig{}
            .with_label("Screenshot to composer")
            .with_size(ComponentSize{pixels(chord_label_w(110.0f)), pixels(22)})
            .with_transparent_bg()
            .with_custom_text_color(on ? theme::text_primary() : theme::text_faint())
            .with_font_size(form_body_px())
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("settings_capture_label"));
    // The chord is fixed (the reference's; never macOS's own Cmd+Shift+3/4/5).
    div(ctx, mk(row.ent(), 2),
        ComponentConfig{}
            .with_label(sc::kChordLabel)
            .with_size(ComponentSize{pixels(110), pixels(26)})
            .with_margin(Margin{.right = pixels(8)})
            .with_custom_background(theme::over_opacity(theme::Color{0,0,0,255}, card_color(), 0.18))
            
            .with_custom_text_color(on ? theme::text_secondary() : theme::text_faint())
            .with_font_size(form_body_px())
            .with_alignment(TextAlignment::Center)
            .with_corner_radius(hanabi::surface::kControlCorner)
            .with_debug_name("settings_capture_chord"));
    const bool toggle = switch_button(ctx, row.ent(), 3, on, "settings_capture_switch", "Screenshot to composer");
    if (toggle) {
        Settings::get().set_capture_hotkey_enabled(!on);
        native_capture_hotkey_set(!on);
    }
    help_line(ctx, parent, id++, "Captures the front window.", "settings_capture_note");

    // The text beside the pixels, its own switch because it needs its own
    // grant. Switching it on without Accessibility opens the helper at
    // once, while the reader is still thinking about capture -- not at the
    // next press, in another app.
    const bool textOn = Settings::get().get_capture_app_text();
    form_rule(ctx, parent, id + 401);
    auto textRow = div(ctx, mk(parent, id++),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(content_w()), pixels(FormMetrics::rowH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("settings_capture_text_row"));
    div(ctx, mk(textRow.ent(), 1),
        ComponentConfig{}
            .with_label("Include app text")
            .with_size(ComponentSize{pixels(std::max(50.0f, content_w() - 62.0f)), pixels(22)})
            .with_transparent_bg()
            .with_custom_text_color(textOn ? theme::text_primary() : theme::text_faint())
            .with_font_size(form_body_px())
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("settings_capture_text_label"));
    if (switch_button(ctx, textRow.ent(), 3, textOn, "settings_capture_text_switch",
                      "Include app text")) {
        Settings::get().set_capture_app_text(!textOn);
        if (!textOn && native_permission_accessibility() != 1) app.captureHelperOpen = true;
    }
    help_line(ctx, parent, id++,
              "Adds the window's title, text and controls as a text file.",
              "settings_capture_text_note");
}

void SettingsSystem::render_shortcut_rows(UIContext<InputAction>& ctx, Entity& parent,
                          AppComponent& app) {
    capture_shortcut_recording(app);
    int id = 20000;
    bool explained = false;
    // Read off the menu and filed by purpose, so a new menu item lands
    // here, in the palette and in the cheat sheet in the same edit.
    // System conventions hide by selector; their chords stay reserved.
    for (const auto purpose : hanabi::menu_catalog::kPurposes) {
    Entity& cardRef = form_card(ctx, parent, id, std::string(purpose));
    id += 2;
    Entity* cardPtr = &cardRef;
    if (!explained) {
        explained = true;
        help_line(ctx, *cardPtr, id++, "Click a shortcut to change it.",
                  "settings_shortcuts_explanation");
    }
    (void)cardPtr;
    for (const auto command : hanabi::menu_catalog::commands_for(purpose)) {
        const auto& item = hanabi::shortcuts::definition(command);
        form_rule(ctx, cardRef, id + 4000);
        auto row = div(ctx, mk(cardRef, id++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(FormMetrics::rowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(std::string("settings_chord_row_") +
                                 std::string(item.key)));
        const bool on = Settings::get().get_shortcut_enabled(item.command);
        const bool armed =
            app.shortcutRecording == static_cast<int>(item.command);

        div(ctx, mk(row.ent(), 1),
            ComponentConfig(item.title)
                .with_size(ComponentSize{pixels(chord_label_w(110.0f)),
                                         pixels(22)})
                .with_transparent_bg()
                .with_custom_text_color(on ? theme::text_primary()
                                           : theme::text_faint())
                .with_font_size(form_body_px())
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(std::string("settings_chord_label_") +
                                 std::string(item.key)));

        const std::string chord =
            armed ? "Press shortcut..."
                  : hanabi::shortcuts::display(
                        Settings::get().get_shortcut(item.command));
        const bool caps =
            on && !armed && !hanabi::keycaps::split(chord).empty();
        auto recorder = button(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(caps ? "" : on ? chord : "Off")
                .with_size(ComponentSize{pixels(110), pixels(26)})
                .with_margin(Margin{.right = pixels(8)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(6)})
                // The padding pushes the keycaps; the label the other
                // state draws needs the same 6pt as an inset.
                .with_text_inset(6.0f, afterhours::ui::kTextInset)
                .with_custom_background(armed ? theme::selected_bg()
                                              : theme::over_opacity(theme::Color{0,0,0,255}, card_color(), 0.18))
                .with_custom_hover_bg(
                    theme::hover_over(theme::over_opacity(theme::Color{0,0,0,255}, card_color(), 0.18)))
                .with_border(armed ? theme::accent() : theme::Color{0,0,0,0}, pixels(1.0f))
                .with_custom_text_color(on ? theme::text_secondary()
                                           : theme::text_faint())
                .with_font_size(form_body_px())
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_debug_name(std::string("settings_chord_record_") +
                                 std::string(item.key)));
        if (caps)
            keycap_row::render(ctx, recorder.ent(), 1, chord,
                               std::string("settings_chord_keys_") +
                                   std::string(item.key),
                               true);
        if (recorder && on) {
            app.shortcutRecording = static_cast<int>(item.command);
            app.triageRecording = -1;
            app.globalRecording = -1;
            app.shortcutMessage.clear();
            ctx.set_focus(recorder.ent().id);
        }

        const bool toggle = switch_button(ctx, row.ent(), 3, on, std::string("settings_chord_switch_") +
                                 std::string(item.key), std::string(item.title));
        if (toggle) {
            Settings::get().set_shortcut_enabled(item.command, !on);
            if (armed) app.shortcutRecording = -1;
        }

        if (!app.shortcutMessage.empty() && armed) {
            help_line(ctx, cardRef, id++, app.shortcutMessage, std::string("settings_chord_refusal_") + std::string(item.key)); if (false) div(ctx, mk(cardRef, id++),
                ComponentConfig{}
                    .with_label(app.shortcutMessage)
                    .with_size(ComponentSize{pixels(content_w()),
                                             pixels(16)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::tag_blocked_fg())
                    .with_font_size(form_body_px())
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name(
                        std::string("settings_chord_refusal_") +
                        std::string(item.key)));
        } else if (Settings::get().get_shortcut(item.command) != item.shortcut || !on) {
            auto reset = button(ctx, mk(cardRef, id++),
                ComponentConfig{}
                    .with_label("Reset " + std::string(item.title) + " to " +
                                hanabi::shortcuts::display(item.shortcut))
                    .with_size(ComponentSize{pixels(content_w()), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_bg())
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(form_body_px())
                    .with_alignment(TextAlignment::Left)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.0f)
                    .with_debug_name(std::string("settings_chord_reset_") +
                                     std::string(item.key)));
            if (reset) {
                Settings::get().set_shortcut_enabled(item.command, true);
                if (!item.shortcut.empty())
                    (void)Settings::get().set_shortcut(item.command, item.shortcut);
                else
                    Settings::get().clear_shortcut(item.command);
            }
        }
    }
    }
}

void SettingsSystem::capture_triage_recording(AppComponent& app, float dt) {
    if (app.triageRecording < 0) return;
    const auto commit = [&](const hanabi::triage::Binding& candidate) {
        const auto command = static_cast<hanabi::triage::Command>(app.triageRecording);
        std::vector<hanabi::triage::Held> held;
        for (const auto& menu : hanabi::menu_catalog::menus())
            for (const auto& entry : menu.items) {
                if (entry.kind == hanabi::menu_catalog::Item::Kind::Command) {
                    const auto bound = Settings::get().get_shortcut(entry.command);
                    if (!bound.empty() && Settings::get().get_shortcut_enabled(entry.command))
                        held.push_back({hanabi::shortcuts::serialize(bound),
                                        std::string(hanabi::shortcuts::definition(entry.command).title)});
                } else if (entry.kind == hanabi::menu_catalog::Item::Kind::System &&
                           !entry.chord.empty()) {
                    held.push_back({hanabi::shortcuts::serialize(entry.chord),
                                    hanabi::menu_catalog::title_of(entry)});
                }
            }
        for (const auto& g : hanabi::globals::kDefinitions)
            if (Settings::get().get_global_enabled(g.slot))
                held.push_back({hanabi::shortcuts::serialize(
                                    Settings::get().get_global_shortcut(g.slot)),
                                std::string(g.title)});
        const auto check = hanabi::triage::validate(
            command, candidate,
            [](hanabi::triage::Command c) {
                return hanabi::triage::parse_binding(Settings::get().get_triage_binding(
                    std::string(hanabi::triage::definition(c).key)));
            },
            held);
        app.triageRecordingFirst.clear();
        if (!check.ok) {
            app.triageMessage = check.explanation;
            return;
        }
        Settings::get().set_triage_binding(
            std::string(hanabi::triage::definition(command).key),
            hanabi::triage::serialize_binding(candidate));
        app.triageMessage.clear();
        app.triageRecording = -1;
    };
    const std::string key = hanabi::keys::triage_token_pressed();
    if (key.empty()) {
        if (!app.triageRecordingFirst.empty()) {
            app.triageRecordingWait += dt;
            if (app.triageRecordingWait > 1.0f)
                commit(hanabi::triage::Binding{app.triageRecordingFirst, ""});
        }
        return;
    }
    if (app.triageRecordingFirst.empty()) {
        app.triageRecordingFirst = key;
        app.triageRecordingWait = 0.0f;
        app.triageMessage.clear();
    } else {
        commit(hanabi::triage::Binding{app.triageRecordingFirst, key});
    }
}

void SettingsSystem::render_triage_rows(UIContext<InputAction>& ctx, Entity& outer,
                        AppComponent& app, float dt) {
    capture_triage_recording(app, dt);
    int id = 30000;
    Entity& parent = form_card(ctx, outer, id, "Inbox triage");
    id += 2;
    help_line(ctx, parent, id++,
              "Plain letters over the thread list. One key, or two for a sequence.",
              "settings_triage_explanation");
    for (const auto& item : hanabi::triage::kDefinitions) {
        const bool on = Settings::get().get_triage_enabled(std::string(item.key));
        const bool armed = app.triageRecording == static_cast<int>(item.command);
        form_rule(ctx, parent, id + 4000);
        auto row = div(ctx, mk(parent, id++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(FormMetrics::rowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(std::string("settings_triage_row_") + std::string(item.key)));
        div(ctx, mk(row.ent(), 1),
            ComponentConfig(item.label)
                .with_size(ComponentSize{pixels(chord_label_w(140.0f)), pixels(22)})
                .with_transparent_bg()
                .with_custom_text_color(on ? theme::text_primary() : theme::text_faint())
                .with_font_size(form_body_px())
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(std::string("settings_triage_label_") + std::string(item.key)));
        const std::string binding = hanabi::triage::display(hanabi::triage::parse_binding(
            Settings::get().get_triage_binding(std::string(item.key))));
        auto recorder = button(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(armed ? (app.triageRecordingFirst.empty()
                                         ? std::string("Press a key...")
                                         : hanabi::triage::display_token(app.triageRecordingFirst) + " then...")
                                  : on ? binding : "Off")
                .with_size(ComponentSize{pixels(140), pixels(26)})
                .with_margin(Margin{.right = pixels(8)})
                .with_custom_background(armed ? theme::selected_bg() : theme::over_opacity(theme::Color{0,0,0,255}, card_color(), 0.18))
                .with_custom_hover_bg(theme::hover_over(theme::over_opacity(theme::Color{0,0,0,255}, card_color(), 0.18)))
                .with_border(armed ? theme::accent() : theme::border(), pixels(1.0f))
                .with_custom_text_color(on ? theme::text_secondary() : theme::text_faint())
                .with_font_size(form_body_px())
                .with_alignment(TextAlignment::Center)
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_debug_name(std::string("settings_triage_record_") + std::string(item.key)));
        if (recorder && on) {
            app.triageRecording = static_cast<int>(item.command);
            app.triageRecordingFirst.clear();
            app.shortcutRecording = -1;
            app.globalRecording = -1;
            app.triageMessage.clear();
            ctx.set_focus(recorder.ent().id);
        }
        const bool toggle = switch_button(ctx, row.ent(), 3, on, std::string("settings_triage_switch_") + std::string(item.key), std::string(item.label));
        if (toggle) {
            Settings::get().set_triage_enabled(std::string(item.key), !on);
            if (armed) app.triageRecording = -1;
        }
        if (armed && !app.triageMessage.empty())
            div(ctx, mk(parent, id++),
                ComponentConfig{}
                    .with_label(app.triageMessage)
                    .with_size(ComponentSize{pixels(content_w()), pixels(16)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::tag_blocked_fg())
                    .with_font_size(form_body_px())
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name(std::string("settings_triage_refusal_") +
                                     std::string(item.key)));
    }
}

void SettingsSystem::render_shortcut_reset(UIContext<InputAction>& ctx, Entity& parent,
                           AppComponent& app) {
    const bool clean = Settings::get().shortcuts_are_default();
    if (app.shortcutResetArmed && !clean) {
        div(ctx, mk(parent, 980),
            ComponentConfig{}
                .with_label("Reset all shortcuts? Defaults return, including switched-off commands. No undo.")
                .with_size(ComponentSize{pixels(content_w()), pixels(32)})
                .with_margin(Margin{.top = pixels(8)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("settings_chord_reset_confirm"));
        auto buttons = div(ctx, mk(parent, 981),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(28)})
                .with_margin(Margin{.top = pixels(6)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_chord_reset_buttons"));
        auto go = button(ctx, mk(buttons.ent(), 1),
            ComponentConfig{}
                .with_label("Reset shortcuts")
                .with_size(ComponentSize{pixels(140), pixels(26)})
                .with_margin(Margin{.right = pixels(8)})
                .with_custom_background(
                    hanabi::surface::destructive_surface())
                .with_custom_hover_bg(theme::hover_over(
                    hanabi::surface::destructive_surface()))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_debug_name("settings_chord_reset_go"));
        auto cancel = button(ctx, mk(buttons.ent(), 2),
            ComponentConfig{}
                .with_label("Cancel")
                .with_size(ComponentSize{pixels(90), pixels(26)})
                .with_custom_background(theme::over_opacity(theme::text_primary(), card_color(), 0.10))
                .with_custom_hover_bg(theme::button_hover_on(theme::panel_bg_2()))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_debug_name("settings_chord_reset_cancel"));
        if (go) {
            Settings::get().reset_shortcuts();
            apply_globals(app);
            app.shortcutResetArmed = false;
        }
        if (cancel) app.shortcutResetArmed = false;
        return;
    }
    app.shortcutResetArmed = false;
    auto reset = button(ctx, mk(parent, 982),
        ComponentConfig{}
            .with_label("Reset all shortcuts")
            .with_size(ComponentSize{pixels(170), pixels(24)})
            .with_margin(Margin{.top = pixels(10), .bottom = pixels(10)})
            .with_disabled(clean)
            .with_custom_background(theme::panel_bg_2())
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
            .with_border(theme::border(), pixels(1.0f))
            .with_custom_text_color(clean ? theme::text_faint()
                                          : theme::text_secondary())
            .with_font_size(theme::type::SM)
            .with_corner_radius(hanabi::surface::kControlCorner)
            .with_debug_name("settings_chord_reset"));
    if (reset && !clean) app.shortcutResetArmed = true;
}

// The sidebar's host call. It reuses the sheet's own row builder, so a pane
// row looks and behaves the same in both places and there is one selection.
void render_settings_pane_list(UIContext<InputAction>& ctx,
                                      Entity& parent, AppComponent& app,
                                      float width, bool rail, float height) {
    SettingsSystem host;
    if (app.settingsPane.empty())
        app.settingsPane =
            cat::pane_info(
                cat::pane_from_slug(Settings::get().get_settings_pane()))
                .slug;
    cat::Focus none;
    none.zone = cat::Zone::Search;
    cat::Focus live;
    live.zone = static_cast<cat::Zone>(app.settingsFocusZone);
    live.index = app.settingsFocusIndex;
    // While a search is live the Nav zone indexes the RESULTS, not the
    // panes -- so the pane list must not read "Nav, 0" as its first row.
    // It did: after Down moved the caret to the first result, the sidebar
    // focused General's button, and Enter pressed THAT (select General)
    // right after the panel had revealed the result (select Notifications).
    // The button ran last and won, so search-and-Enter always landed on
    // General. No pane row is focused while searching.
    const bool searching = !cat::normalize_query(app.settingsQuery).empty();
    host.render_nav(ctx, parent, app, cat::pane_from_slug(app.settingsPane),
                    width, height, rail, searching ? none : live,
                    /*hosted=*/true);
    hosted_focus_anchor() = host.focusAnchor_;
}

}  // namespace ecs
