// The tab strip and the flow that moves tabs through it.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)
#include "system_units.h"

#include "tab_bar_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_tab_bar_system() {
    return std::make_unique<TabBarSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_tab_flow_system() {
    return std::make_unique<TabFlowSystem>();
}

model::LayoutDrop TabBarSystem::held_drop(const AppComponent& app, const TabStripComponent& strip,
                            const LayoutComponent& layout,
                            const std::vector<StripRun>& runs) const {
    (void)runs;
    if (!strip.dragging || strip.dragTabId.empty()) return {};
    const std::string& id = strip.dragTabId;
    const model::LayoutPlace place = model::layout_place_of(app.layoutDocument, id);
    if (!place.found) return {};
    // A group can't land inside itself. The document refuses that move,
    // but a preview that promised it first reads as a drag that snapped
    // back for no reason, so its own cells aren't targets at all.
    std::vector<std::string> excluded;
    if (const auto* window = app.layoutDocument.live_window())
        if (const model::LayoutNode* node = model::layout_find(window->root, place.node)) {
            const std::function<void(const model::LayoutNode&)> walk =
                [&](const model::LayoutNode& at) {
                    for (const model::LayoutNode& child : at.children) {
                        excluded.push_back(child.id);
                        walk(child);
                    }
                };
            walk(*node);
        }
    std::vector<model::LayoutStripFrame> strips;
    std::vector<model::LayoutPanelFrame> panels;
    for (const model::ShellLeaf& leaf : shellFrame_.leaves) {
        const double sh = leaf.mini ? 36.0 : layout.tabStripHeight;
        model::LayoutStripFrame sf;
        sf.tabs = leaf.tabs;
        sf.rect = {leaf.rect.x, leaf.rect.y, leaf.rect.width, sh};
        if (const auto* window = app.layoutDocument.live_window())
            if (const model::LayoutNode* node = model::layout_find(window->root, leaf.tabs)) {
                if (leaf.mini) {
                    // The mini rail's own widths and scroll, because a
                    // gap index read off uniform slots lands a tab one
                    // place from where the reader let go of it.
                    namespace mini = theme::geometry::tabs::mini;
                    const auto scrolled = miniScroll_.find(leaf.tabs);
                    double x = leaf.rect.x + 9.0 -
                               (scrolled == miniScroll_.end() ? 0.0 : scrolled->second.x);
                    for (const model::LayoutNode& child : node->children) {
                        const double w = model::layout_tab_id(child) == leaf.selected
                                             ? mini::kSelectedWidth
                                             : mini::kUnselectedWidth;
                        sf.headers.push_back({child.id, {x, leaf.rect.y, w, sh}});
                        x += w + mini::kSpacing;
                    }
                } else {
                    // Headers at uniform slots are enough for an outer
                    // strip's gap index; the drawn strip owns the exact
                    // widths, and its own reorder reads those below.
                    const double w = node->children.empty() ? 0.0
                        : std::min(212.0, leaf.rect.width / static_cast<double>(node->children.size()));
                    for (std::size_t i = 0; i < node->children.size(); ++i)
                        sf.headers.push_back({node->children[i].id,
                                              {leaf.rect.x + 9.0 + i * (w + 6.0), leaf.rect.y, w, sh}});
                }
            }
        strips.push_back(std::move(sf));
        model::LayoutPanelFrame pf;
        pf.tabs = leaf.tabs;
        pf.node = leaf.selected;
        pf.rect = leaf.rect;
        panels.push_back(std::move(pf));
    }
    return model::layout_resolve_drop(strip.dragCurX, strip.dragCurY, strips, panels,
                                      place.node, excluded);
}

void TabBarSystem::for_each_with(Entity&, UIContext<InputAction>& ctx, float) {
    hanabi::prof::Scope _sys("system.tab_bar");
    auto* layoutP = find_singleton<LayoutComponent>();
    auto* appP = find_singleton<AppComponent>();
    auto* stripP = find_singleton<TabStripComponent>();
    if (!layoutP || !appP || !stripP) return;
    auto& layout = *layoutP;
    auto& app = *appP;
    auto& strip = *stripP;

    // The focused pane's tab, not the active marker's: a cell has no tab
    // entity for the marker to sit on, so the marker still names an
    // outer tab while the keyboard is inside a Multiplex.
    const auto focused_tab = [&]() -> std::string {
        if (!app.pane().selectedId.empty()) return app.pane().selectedId;
        const Tab* active = model::active_tab(strip);
        return active != nullptr ? active->sessionId : std::string();
    };
    if (app.requestCloseActiveTab) {
        app.requestCloseActiveTab = false;
        if (const std::string id = focused_tab(); !id.empty())
            model::request_close(strip, app, id, model::CloseIntent::Aimed);
    }
    if (app.requestCloseKeptTab) {
        app.requestCloseKeptTab = false;
        if (const std::string id = focused_tab(); !id.empty() && model::tab_host_is_key())
            model::request_close(strip, app, id, model::CloseIntent::Forced);
    }
    {
        const Tab* active = model::active_tab(strip);
        menubar_set_command_enabled(static_cast<int>(hanabi::shortcuts::Command::CloseKeptTab),
                                    active != nullptr && active->pinned && model::tab_host_is_key());
    }

    // Reopen the last closed node, serviced beside the close it undoes so
    // the two read as one rule. The document puts it back where it came
    // from -- its strip, or the pane it sat beside -- rather than opening
    // the thread again in whichever pane happens to be focused.
    if (app.requestReopenClosedTab) {
        app.requestReopenClosedTab = false;
        model::reopen_closed(strip, app);
    }

    // ---- Workspaces (iss-xxxx Station layout) -------------------------
    // Seed once from Settings, then keep the model in sync with the
    // strip: open chats join the active workspace, closed chats leave.
    if (!app.workspacesSeeded) {
        app.workspacesSeeded = true;
        const std::string saved = Settings::get().get_workspaces_json();
        if (!saved.empty()) {
            const auto j = nlohmann::json::parse(saved, nullptr, false);
            if (j.is_object() && j.contains("workspaces") && j["workspaces"].is_array()) {
                model::WorkspaceSwitcher loaded;
                loaded.workspaces.clear();
                for (const auto& w : j["workspaces"]) {
                    model::Workspace ws;
                    ws.name = w.value("name", std::string("Workspace"));
                    if (w.contains("sessions") && w["sessions"].is_array())
                        for (const auto& s : w["sessions"])
                            if (s.is_string()) ws.sessionIds.push_back(s.get<std::string>());
                    loaded.workspaces.push_back(std::move(ws));
                }
                if (!loaded.workspaces.empty()) {
                    loaded.activeIndex = std::clamp(j.value("active", 0), 0, loaded.count() - 1);
                    app.workspaces = std::move(loaded);
                }
            }
        }
    }
    if (app.restoreDone) {
        std::vector<std::string> openIds;
        openIds.reserve(strip.tabOrder.size());
        for (auto id : strip.tabOrder) {
            auto o = EntityHelper::getEntityForID(id);
            if (o.valid() && o->has<Tab>() && !model::is_surface_tab(o->get<Tab>().sessionId))
                openIds.push_back(o->get<Tab>().sessionId);
        }
        app.workspaces.syncChats(openIds);
    }
    auto switch_to_session = [&](const std::string& sessionId) {
        for (auto id : strip.tabOrder) {
            auto o = EntityHelper::getEntityForID(id);
            if (o.valid() && o->has<Tab>() && o->get<Tab>().sessionId == sessionId) {
                if (o->has<ActiveTab>()) model::keep_tab(o.asE());
                switch_to_tab(app, o.asE());
                return;
            }
        }
    };
    auto select_workspace = [&](int idx) {
        if (!app.workspaces.valid(idx)) return;
        app.workspaces.select(idx);
        const auto& ws = app.workspaces.workspaces[static_cast<std::size_t>(idx)];
        const std::string current = app.pane().selectedId;
        if (std::find(ws.sessionIds.begin(), ws.sessionIds.end(), current) != ws.sessionIds.end())
            return;
        if (!ws.sessionIds.empty()) switch_to_session(ws.sessionIds.front());
    };
    auto persist_workspaces = [&]() {
        nlohmann::json j;
        j["active"] = app.workspaces.activeIndex;
        j["workspaces"] = nlohmann::json::array();
        for (const auto& w : app.workspaces.workspaces) {
            nlohmann::json entry;
            entry["name"] = w.name;
            entry["sessions"] = w.sessionIds;
            j["workspaces"].push_back(std::move(entry));
        }
        Settings::get().set_workspaces_json(j.dump());
    };
    if (app.requestSelectWorkspaceSlot != 0) {
        const int slot = app.requestSelectWorkspaceSlot;
        app.requestSelectWorkspaceSlot = 0;
        const int at = hanabi::shortcuts::tab_index_for_slot(slot, app.workspaces.count());
        if (at >= 0) select_workspace(at);
    }

    // Cmd 1..9. The slot is resolved against the ORDER the strip renders,
    // so a pinned tab counts where it sits and a tab scrolled out of the
    // strip is still the nth one. What the chord then does is exactly what
    // clicking that tab does -- commit it if it is the one already showing
    // a preview, switch to it otherwise -- and switch_to_tab opens it in
    // the focused pane, which is what keeps a split independent.
    if (app.requestSelectTabSlot != 0) {
        const int slot = app.requestSelectTabSlot;
        app.requestSelectTabSlot = 0;
        if (const std::vector<std::string> cell = focused_cell_tabs(app);
            !cell.empty()) {
            const int at = hanabi::shortcuts::tab_index_for_slot(
                slot, static_cast<int>(cell.size()));
            if (at >= 0) switch_cell_tab(app, strip, cell[static_cast<size_t>(at)]);
        } else {
        const std::vector<afterhours::EntityID> slotRun = focused_run(strip, app);
        const int at = hanabi::shortcuts::tab_index_for_slot(
            slot, static_cast<int>(slotRun.size()));
        if (at >= 0) {
            auto opt = EntityHelper::getEntityForID(
                slotRun[static_cast<size_t>(at)]);
            if (opt.valid() && opt->has<Tab>()) {
                if (opt->has<ActiveTab>()) {
                    model::keep_tab(opt.asE());
                    // Same rule as the chip click: the slot chord is
                    // also a way back from a shelf view.
                    if (app.view != SmartView::Chat)
                        switch_to_tab(app, opt.asE());
                } else {
                    switch_to_tab(app, opt.asE());
                }
            }
        }
        }
    }

    // Relative moves (Cmd [ / Cmd ], Cmd Opt arrows, Ctrl Tab), against
    // the same rendered order as the slots. "Here" is the tab the FOCUSED
    // pane shows, so a split steps the pane the reader is in; the landing
    // tab then opens exactly the way a click on it would.
    if (app.requestTabStep != 0) {
        const hanabi::shortcuts::TabStep step{app.requestTabStep,
                                              app.requestTabStepWraps};
        app.requestTabStep = 0;
        app.requestTabStepWraps = false;
        if (const std::vector<std::string> cell = focused_cell_tabs(app);
            !cell.empty()) {
            int here = -1;
            for (std::size_t i = 0; i < cell.size(); ++i)
                if (cell[i] == app.pane().selectedId) here = static_cast<int>(i);
            const int at = hanabi::shortcuts::tab_index_after_step(
                here, static_cast<int>(cell.size()), step);
            if (at >= 0) switch_cell_tab(app, strip, cell[static_cast<size_t>(at)]);
        } else {
        const std::vector<afterhours::EntityID> stepRun = focused_run(strip, app);
        const int count = static_cast<int>(stepRun.size());
        int here = -1;
        int activeAt = -1;
        for (int i = 0; i < count; ++i) {
            auto opt = EntityHelper::getEntityForID(
                stepRun[static_cast<size_t>(i)]);
            if (!opt.valid() || !opt->has<Tab>()) continue;
            if (opt->get<Tab>().sessionId == app.pane().selectedId) here = i;
            if (opt->has<ActiveTab>()) activeAt = i;
        }
        if (here < 0) here = activeAt;
        const int at = hanabi::shortcuts::tab_index_after_step(here, count, step);
        if (at >= 0) {
            auto opt = EntityHelper::getEntityForID(
                stepRun[static_cast<size_t>(at)]);
            if (opt.valid() && opt->has<Tab>()) switch_to_tab(app, opt.asE());
        }
        }
    }

    const auto& whole = layout.tabStrip;
    if (whole.height <= 0.0f || whole.width <= 0.0f) return;
    Entity& uiRoot = ui_imm::getUIRootEntity();
    // The titlebar drags the window; a double-click zooms. That means the
    // whole 20pt band, not only the piece over the workspace -- grabbing
    // above the sidebar did nothing, which is most of what a person calls
    // the titlebar. Empty space in a top strip joins it below, once the
    // strip knows where its tabs end. Controls standing in the band keep
    // their presses: the sidebar actions, and the zoom plate or its map.
    // The traffic lights and resize edges never reach here at all, because
    // the native pointer monitor leaves those presses to AppKit.
    static bool windowDrag = false;
    static double bandLast = -1.0;
    const auto begin_window_drag = [&] {
        if (windowDrag) return;
        windowDrag = true;
        metal_window_drag(0);
    };
    const auto end_window_drag = [&] {
        if (!windowDrag) return;
        windowDrag = false;
        metal_window_drag(2);
    };
    {
        const RectangleType band{0.0f, 0.0f, hanabi::viewport::width(),
                                 layout.dragBandH};
        const auto inside = [&](RectangleType r) {
            return r.width > 0.0f && afterhours::ui::is_mouse_inside(ctx.mouse.pos, r);
        };
        const bool sidebarActions =
            layout.sidebarShown && !layout.sidebarCollapsed &&
            inside({layout.sidebar.x + layout.sidebar.width - 64.0f,
                    layout.sidebar.y, 64.0f, 32.0f});
        const bool zoomed = !model::effective_pane_zoom(app).nodes.empty();
        const bool zoomChrome =
            zoomed && ctx.mouse.pos.x >= hanabi::viewport::width() - 336.0f;
        if (ctx.mouse.just_pressed && inside(band) && !sidebarActions && !zoomChrome) {
            const double now = hanabi::ui_clock::now_seconds();
            if (bandLast >= 0.0 && now - bandLast < 0.4) {
                metal_window_zoom();
                bandLast = -1.0;
            } else {
                bandLast = now;
                begin_window_drag();
            }
        } else if (windowDrag && ctx.mouse.left_down) {
            metal_window_drag(1);
        } else if (windowDrag) {
            end_window_drag();
        }
    }
    const std::vector<StripRun> runs = strip_runs(app, strip, layout);
    (void)whole;
    for (std::size_t runIndex = 0; runIndex < runs.size(); ++runIndex) {
        const StripRun& run = runs[runIndex];
        const auto& r = run.rect;
        const std::vector<afterhours::EntityID>& ids = run.ids;
        const int idBase = runIndex == 0 ? 0 : static_cast<int>(runIndex) * 100000;
        TabStripComponent::RunState& st = strip.run_state(runIndex);
        // A strip derives from the selected pane's canvas, falling back to
        // the app theme when the selection isn't a conversation. The bed
        // under it doesn't follow, which theme::chrome_shell() is for.
        const int paneIndex = run.group;
        const std::string& shown =
            app.panes[static_cast<std::size_t>(app.clamp_pane(paneIndex))]
                .selectedId;
        const theme::PaneScope paneTheme = thread_scope(shown);

        // Strip background. The colour is taken here, under the
        // pane's scope, because a draw closure runs after the scope
        // has ended and would read the app theme back -- which is how
        // a light conversation kept a dark rail over its light tabs.
        div(ctx, mk(uiRoot, 900 + idBase),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(r.width), pixels(r.height)})
                .with_absolute_position()
                .with_translate(r.x, r.y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_bg([r, flush = run.groupSelected, rail = tab_colors::strip_bg()](RectangleType) {
                    (void)flush;
                    if (shell::backdrop_on())
                        shell::draw_rounded(RectangleType{r.x, r.y, r.width, r.height},
                                            theme::radius::kWindowFrame,
                                            rail);
                    else
                        afterhours::draw_rectangle(
                            RectangleType{r.x, r.y, r.width, r.height},
                            rail);
                })
                .with_render_layer(6)
                .with_debug_name(runIndex == 0 ? std::string("tab_strip")
                                     : "tab_strip_" + std::to_string(runIndex + 1)));

        // Station rows (run 0 only): workspace bar, then session chips.
        // Additive over the Classic strip -- the tabs below are unchanged;
        // Station only grows the strip (LayoutSystem) and fills the two
        // new rows. Closing a workspace never closes a tab: its chats
        // fall into the active workspace on the next sync.
        if (runIndex == 0 && layout.stationLayout) {
            const float wsY = r.y + 3.0f;
            const float wsH = 22.0f;
            float wx = r.x + 4.0f;
            for (int wi = 0; wi < app.workspaces.count(); ++wi) {
                const auto& ws = app.workspaces.workspaces[static_cast<std::size_t>(wi)];
                const std::string label = model::chip_help(ws.name, wi, true);
                const float ww = std::clamp(static_cast<float>(label.size()) * 7.0f + 20.0f, 76.0f, 190.0f);
                const bool activeWs = wi == app.workspaces.activeIndex;
                auto chip = button(
                    ctx, mk(uiRoot, 7000 + wi),
                    ComponentConfig{}
                        .with_label(label)
                        .with_size(ComponentSize{pixels(ww), pixels(wsH)})
                        .with_absolute_position()
                        .with_translate(wx, wsY)
                        .with_custom_background(activeWs ? tab_colors::tab_active() : tab_colors::tab_inactive())
                        .with_custom_text_color(activeWs ? tab_colors::tab_text_act() : tab_colors::tab_text())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Center)
                        .with_justify_content(JustifyContent::Center)
                        .with_align_items(AlignItems::Center)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_corner_radius(5.0f)
                        .with_render_layer(7)
                        .with_debug_name(activeWs ? std::string("workspace_active")
                                                  : "workspace_" + std::to_string(wi)));
                hanabi::a11y::set_name(chip.ent(), "Workspace: " + ws.name + (activeWs ? ", active" : ""));
                if (chip) { select_workspace(wi); persist_workspaces(); }
                wx += ww + 4.0f;
            }
            auto addBtn = button(
                ctx, mk(uiRoot, 7010),
                ComponentConfig{}
                    .with_label("+")
                    .with_size(ComponentSize{pixels(26), pixels(wsH)})
                    .with_absolute_position()
                    .with_translate(wx, wsY)
                    .with_custom_background(tab_colors::tab_inactive())
                    .with_custom_text_color(tab_colors::tab_text())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(5.0f)
                    .with_render_layer(7)
                    .with_debug_name("workspace_new"));
            hanabi::a11y::set_name(addBtn.ent(), "New workspace");
            if (addBtn) { app.workspaces.add(); persist_workspaces(); }
            // Active-workspace actions, at the bar's right edge.
            const std::array<std::pair<const char*, const char*>, 4> acts{{
                {"Rename", "workspace_rename"}, {"Duplicate", "workspace_duplicate"},
                {"Close", "workspace_close"}, {"Close others", "workspace_close_others"}}};
            float ax = r.x + r.width - 4.0f;
            for (int ai = 3; ai >= 0; --ai) {
                const float aw = ai == 3 ? 92.0f : 76.0f;
                ax -= aw;
                auto act = button(
                    ctx, mk(uiRoot, 7020 + ai),
                    ComponentConfig{}
                        .with_label(acts[static_cast<std::size_t>(ai)].first)
                        .with_size(ComponentSize{pixels(aw - 4.0f), pixels(wsH)})
                        .with_absolute_position()
                        .with_translate(ax, wsY)
                        .with_custom_background(tab_colors::tab_inactive())
                        .with_custom_text_color(tab_colors::tab_text())
                        .with_font_size(theme::type::DESIGN_BUTTON)
                        .with_font_weight(afterhours::colors::FontWeight::Medium)
                        .with_alignment(TextAlignment::Center)
                        .with_justify_content(JustifyContent::Center)
                        .with_align_items(AlignItems::Center)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_corner_radius(5.0f)
                        .with_render_layer(7)
                        .with_debug_name(acts[static_cast<std::size_t>(ai)].second));
                if (act) {
                    const int cur = app.workspaces.activeIndex;
                    if (ai == 0) {
                        app.renameOpen = true;
                        app.renameSessionId = std::string(model::kRenameWorkspacePrefix) + std::to_string(cur);
                        app.renameDraft = app.workspaces.workspaces[static_cast<std::size_t>(cur)].name;
                        app.renameError.clear();
                        app.renameSubmit = false;
                    } else if (ai == 1) { app.workspaces.duplicate(cur); persist_workspaces(); }
                    else if (ai == 2) { app.workspaces.close(cur); persist_workspaces(); }
                    else { app.workspaces.closeOthers(cur); persist_workspaces(); }
                }
                ax -= 4.0f;
            }
            // Session chips: every open chat once, under its workspace.
            const float chipY = wsY + wsH + 4.0f;
            float cx = r.x + 4.0f;
            const auto chips = app.workspaces.sessionChips(true, app.pane().selectedId);
            for (std::size_t ci = 0; ci < chips.size(); ++ci) {
                const auto& chipInfo = chips[ci];
                const std::string title = model::tab_label_for(app, chipInfo.sessionId);
                const std::string hint = model::chip_hint(static_cast<int>(ci), true);
                const std::string label = hint.empty() ? title : title + "  " + hint;
                const float cw = std::clamp(static_cast<float>(label.size()) * 7.0f + 18.0f, 70.0f, 190.0f);
                if (cx + cw > r.x + r.width - 4.0f) break;
                ComponentConfig chipCfg = hanabi::ui::built_config(
                    ComponentConfig{}
                        .with_label(label)
                        .with_size(ComponentSize{pixels(cw), pixels(wsH)})
                        .with_absolute_position()
                        .with_translate(cx, chipY)
                        .with_custom_background(chipInfo.isSelected ? tab_colors::tab_active() : tab_colors::tab_inactive())
                        .with_custom_text_color(chipInfo.isSelected ? tab_colors::tab_text_act() : tab_colors::tab_text())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Center)
                        .with_justify_content(JustifyContent::Center)
                        .with_align_items(AlignItems::Center)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_corner_radius(5.0f)
                        .with_render_layer(7)
                        .with_debug_name(chipInfo.isSelected ? std::string("session_chip_active")
                                                             : "session_chip_" + chipInfo.sessionId));
                hanabi::title_emoji::apply(
                    chipCfg, label,
                    chipInfo.isSelected ? tab_colors::tab_text_act()
                                        : tab_colors::tab_text());
                auto chipBtn = button(ctx, mk(uiRoot, 7100 + static_cast<int>(ci)),
                                      chipCfg);
                hanabi::a11y::set_name(chipBtn.ent(), "Chat: " + title);
                if (chipBtn) {
                    app.workspaces.select(chipInfo.workspace);
                    switch_to_session(chipInfo.sessionId);
                    persist_workspaces();
                }
                cx += cw + 4.0f;
            }
        }

        float tabX = r.x;
        // The tabs occupy the BOTTOM band of the strip; the band above them is
        // left clear (frameless-window drag zone / traffic lights). The tab's
        // bottom edge sits ON the strip's hairline so the hairline reads as the
        // shelf the tabs stand on.
        const float tabH = std::min(layout.tabStripTabHeight, r.height);
        const float tabY = r.y + r.height - tabH;
        // The December strip: 212 at most, 6 between tabs, and the run
        // starts a foot's reach in so the first selected tab's foot lands
        // on the pane's edge.
        const float minW = model::kTabMinWidth;
        const float maxWCap = model::kTabMaxWidth;
        const float gap = model::kTabGap;
        // The strip's own left inset: the first tab does not touch the divider.
        const float stripPadL =
            run.firstTop && (!layout.sidebarShown || layout.sidebarCollapsed)
                ? std::max(model::kTabStripInset, 84.0f - r.x)
                : model::kTabStripInset;
        // Room reserved at the right end for the split button and the
        // new-tab (+) button, so a full strip of tabs never runs
        // underneath either.
        const float kNewTabW = model::kNewTabColumnW;
        const float kSplitW = run.selected.empty() ? 0.0f : 28.0f;
        // Right edge the tabs must never cross.
        const float stripRight = r.x + r.width - kNewTabW - kSplitW;
        // Left edge of the tab run (the strip's inset).
        const float runLeft = r.x + stripPadL;
        // Chrome-style overflow ladder: tabs shrink to share the strip down to
        // minW, and below that the strip SCROLLS (scrollX) instead of shrinking
        // them into illegibility.

        // Cap total tab area so N tabs (plus the gaps between them) never
        // overflow the strip. If the tabs at their natural width would exceed
        // the available strip, shrink the per-tab width so they share the space
        // evenly — but never below minW. Below minW the strip SCROLLS instead
        // of shrinking further (Chrome model), keeping every tab legible.
        // This uniform width keeps the drag-reorder slot math (slotStride)
        // valid. All computed by the pure, unit-tested model.
        const size_t nTabs = ids.size();
        // The width the tab run may use: the strip less its left inset and the
        // + button's reserved slot.
        const float runW = std::max(0.0f, r.width - stripPadL - kNewTabW - kSplitW);
        // A close burst holds the widths where they were until the
        // pointer leaves the strip.
        const bool pointerInStrip = afterhours::ui::is_mouse_inside(
            ctx.mouse.pos, RectangleType{r.x, tabY, r.width, tabH});
        if (!pointerInStrip || nTabs >= st.frozenCount) st.frozenCount = nTabs;
        const size_t widthCount = std::max(nTabs, st.frozenCount);
        const float uniformW =
            model::compute_tab_width(runW, widthCount, minW, maxWCap, gap);

        // The per-tab horizontal advance (a full slot: tab width + the gap).
        const float slotStride = uniformW + gap;

        // How far the strip can scroll (content beyond the visible strip).
        const float maxScroll =
            model::compute_max_scroll(runW, nTabs, uniformW, gap);

        // ---- Horizontal scroll input --------------------------------------
        // The rail scrolls on a horizontal trackpad swipe and on a
        // vertical wheel over it, the whole strip rather than only
        // the band the tabs occupy. Only the rail under the pointer
        // moves: Shift used to scroll every pane's rail at once, and
        // reading the wheel unconditionally spent it for the scroll
        // views below in the harness, where a delta is read once.
        {
            const bool overStrip = afterhours::ui::is_mouse_inside(
                ctx.mouse.pos, RectangleType{r.x, r.y, r.width, r.height});
            if (maxScroll > 0.0f && overStrip) {
                const auto wheel = afterhours::input::get_mouse_wheel_move_v();
                const float delta = wheel.x != 0.0f ? wheel.x : wheel.y;
                if (delta != 0.0f)
                    st.scrollX = model::clamp_scroll(
                        st.scrollX + rail_wheel_px(delta, slotStride),
                        maxScroll);
            }
        }
        // Keep this pane's SELECTED tab visible when the selection, the
        // tab count, or the room changes -- a click, the keyboard, a
        // reopened tab, a resize. The global ActiveTab marker only
        // names one pane's tab, so it left every other pane's rail
        // wherever it happened to be. Also re-clamp scrollX every
        // frame, since the strip or the count may have changed.
        {
            size_t activeIdx = ids.size();
            afterhours::EntityID activeId =
                std::numeric_limits<afterhours::EntityID>::max();
            for (size_t i = 0; i < ids.size(); ++i) {
                auto o = EntityHelper::getEntityForID(ids[i]);
                if (o.valid() && o->has<Tab>() &&
                    o->get<Tab>().sessionId == run.selected) {
                    activeIdx = i;
                    activeId = ids[i];
                    break;
                }
            }
            st.scrollX = model::clamp_scroll(st.scrollX, maxScroll);
            const bool visibilityChanged =
                activeId != st.visibleActive ||
                activeIdx != st.visibleActiveIndex ||
                nTabs != st.visibleTabCount || runW != st.visibleRunWidth;
            if (visibilityChanged && activeIdx < ids.size())
                st.scrollX = model::scroll_to_show(
                    activeIdx, st.scrollX, runW, uniformW, gap, nTabs);
            st.visibleActive = activeId;
            st.visibleActiveIndex = activeIdx;
            st.visibleTabCount = nTabs;
            st.visibleRunWidth = runW;
        }
        // Every tab's non-drag left edge is shifted left by the scroll offset.
        const float scrollOff = st.scrollX;
        // baseX is the (possibly off-screen-left) origin of slot 0. All slot
        // layout is relative to baseX; the visible viewport is still [r.x,
        // stripRight]. When scrollOff==0 (everything fits) baseX==r.x, so the
        // no-overflow path is byte-identical to before.
        const float baseX = r.x + stripPadL - scrollOff;

        // Empty trailing strip space double-clicks into a new conversation
        // in that exact strip, unless a close burst has frozen the widths
        // -- then the empty space is where the closed tabs were, and the
        // reader is still closing.
        if (ctx.mouse.just_pressed && st.frozenCount == nTabs) {
            const float tabsEnd = baseX + model::compute_content_width(nTabs, uniformW, gap);
            if (ctx.mouse.pos.x > tabsEnd && ctx.mouse.pos.x < stripRight &&
                ctx.mouse.pos.y >= tabY && ctx.mouse.pos.y < tabY + tabH) {
                const double now = hanabi::ui_clock::now_seconds();
                if (st.lastEmptyPress >= 0.0 && now - st.lastEmptyPress < 0.4 &&
                    std::abs(ctx.mouse.pos.x - st.lastEmptyX) < 6.0f) {
                    st.lastEmptyPress = -1.0;
                    end_window_drag();
                    if (app.groupCount > 1) {
                        app.focusedPane = run.group;
                        app.paneFocusPending = run.group;
                    }
                    app.requestNewThread = true;
                } else {
                    st.lastEmptyPress = now;
                    st.lastEmptyX = ctx.mouse.pos.x;
                    // The empty end of a strip at the window's top is
                    // titlebar, exactly as it is in a browser. Only that
                    // strip: a nested pane's rail isn't the window's edge,
                    // and tabs, the + column and close marks
                    // never reach this branch.
                    if (r.y <= layout.dragBandH + 1.0f) begin_window_drag();
                }
            }
        }

        // ---- Drag-to-reorder input (manual hit-testing, mirrors the strip's
        // own is_mouse_inside checks). We only ever *record* intent here; the
        // actual tabOrder mutation happens in model::reorder_tab on release. A
        // press becomes a real drag only after the cursor moves past
        // DRAG_THRESHOLD_PX, so a plain click still falls through to focus.
        auto index_of = [&](afterhours::EntityID id) -> size_t {
            for (size_t i = 0; i < ids.size(); ++i)
                if (ids[i] == id) return i;
            return ids.size();
        };
        // The close-button hit area for tab drawn at left edge x (matches the
        // × geometry below) — a press there must NOT start a drag.
        auto over_close = [&](float x, float tabW, bool pinned) {
            if (pinned) return false;
            const float closeW = tab_colors::kCloseBoxPx;
            float closeX = x + tabW - tab_colors::kChipPadPx - closeW;
            float closeY = tabY + (tabH - closeW) * 0.5f;
            return afterhours::ui::is_mouse_inside(
                ctx.mouse.pos, RectangleType{closeX, closeY, closeW, closeW});
        };
        auto tab_is_pinned = [&](afterhours::EntityID id) {
            auto o = EntityHelper::getEntityForID(id);
            return o.valid() && o->has<Tab>() && o->get<Tab>().pinned;
        };

        if (ctx.mouse.just_pressed && nTabs > 0) {
            // Which slot (scrolled layout) did we press over? Slots advance by
            // slotStride from baseX; only slots overlapping the visible strip
            // are pressable. (With scroll, tabs keep uniformW.)
            for (size_t i = 0; i < nTabs; ++i) {
                const float px = baseX + slotStride * static_cast<float>(i);
                // The same span the tab draws in, so a press in the
                // sidebar or the beyond-strip gutter doesn't count and
                // the close mark the reader sees is the one excluded.
                const auto span = model::visible_tab_span(px, uniformW, runLeft, stripRight);
                if (!span.visible) continue;
                bool inside = afterhours::ui::is_mouse_inside(
                    ctx.mouse.pos,
                    RectangleType{span.x, tabY, span.width, tabH});
                if (inside && !over_close(span.x, span.width, tab_is_pinned(ids[i]))) {
                    // A modified press selects and stops there. It must not
                    // zoom, switch or become a drag: the reader is collecting
                    // tabs, and moving the pane under them would lose the
                    // place the range started from.
                    if (hanabi::keys::shift_down() || hanabi::keys::cmd_down()) {
                        if (auto o = EntityHelper::getEntityForID(ids[i]);
                            o.valid() && o->has<Tab>()) {
                            std::vector<std::string> runIds;
                            for (const auto id : ids) {
                                auto tab = EntityHelper::getEntityForID(id);
                                if (tab.valid() && tab->has<Tab>())
                                    runIds.push_back(tab->get<Tab>().sessionId);
                            }
                            model::apply_tab_selection(
                                strip, runIds, o->get<Tab>().sessionId,
                                hanabi::keys::shift_down(), run.selected);
                        }
                        strip.clear_drag();
                        break;
                    }
                    strip.clear_tab_selection();
                    if (auto o = EntityHelper::getEntityForID(ids[i]);
                        o.valid() && o->has<Tab>() &&
                        handle_double_click(app, strip, layout,
                                            o->get<Tab>().sessionId))
                        break;
                    strip.dragCandidate = ids[i];
                    strip.dragMini = false;
                    if (auto o = EntityHelper::getEntityForID(ids[i]);
                        o.valid() && o->has<Tab>())
                        strip.dragTabId = o->get<Tab>().sessionId;
                    strip.dragFromIndex = run.start + i;
                    strip.dragStartX = ctx.mouse.pos.x;
                    strip.dragCurX = ctx.mouse.pos.x;
                    strip.dragStartY = ctx.mouse.pos.y;
                    strip.dragCurY = ctx.mouse.pos.y;
                    strip.dragging = false;
                    if (std::getenv("HANABI_DRAG_LOG"))
                        std::fprintf(stderr, "[drag] tab candidate run=%zu i=%zu at %.0f,%.0f\n",
                                     runIndex, i, ctx.mouse.pos.x, ctx.mouse.pos.y);
                    break;
                }
            }
        } else if (ctx.mouse.left_down && strip.has_drag_candidate()) {
            strip.dragCurX = ctx.mouse.pos.x;
            strip.dragCurY = ctx.mouse.pos.y;
            // Vertically only once the pointer has really left the
            // strip, so a click that wobbles a few points still clicks.
            if (drag_travelled(strip)) strip.dragging = true;
        } else if (ctx.mouse.just_released && strip.has_drag_candidate() && !strip.dragMini &&
                   (index_of(strip.dragCandidate) < nTabs ||
                    (runIndex == 0 &&
                     std::find(strip.tabOrder.begin(), strip.tabOrder.end(), strip.dragCandidate) ==
                         strip.tabOrder.end()))) {
            size_t from = index_of(strip.dragCandidate);
            // A conversation tab dragged DOWN out of the strip and dropped on
            // the right half of the pane area opens beside the one on screen
            // (the reference's tab-to-split drop) -- the tab menu's "Open in
            // Split" by hand. A surface tab (Settings, Home) has no split.
            const auto draggedTab = EntityHelper::getEntityForID(strip.dragCandidate);
            const std::string draggedId =
                draggedTab.valid() && draggedTab->has<Tab>() ? draggedTab->get<Tab>().sessionId
                                                              : std::string();
            strip.dragCurX = ctx.mouse.pos.x;
            strip.dragCurY = ctx.mouse.pos.y;
            if (drag_travelled(strip)) strip.dragging = true;
            const model::LayoutDrop drop =
                app.view == SmartView::Chat ? held_drop(app, strip, layout, runs)
                                            : model::LayoutDrop{};
            const bool ownStrip = drop.kind == model::LayoutDrop::Kind::Strip &&
                                  drop.tabs == run.tabs;
            bool wasClick = !strip.dragging;
            if (strip.dragging && drop.valid() && !ownStrip && !draggedId.empty()) {
                model::sync_layout_from_ui(strip, app);
                if (model::layout_apply_drop(app.layoutDocument, draggedId, drop)) {
                    model::materialize_layout(strip, app);
                    app.view = SmartView::Chat;
                }
                ctx.mouse.just_pressed = false;
            } else if (strip.dragging && from < nTabs && nTabs > 1) {
                // Center-x of the dragged tab follows the cursor, clamped so it
                // never leaves the strip (matches the render-side clamp).
                float origCenter =
                    baseX + slotStride * static_cast<float>(from) + uniformW * 0.5f;
                float draggedLeftR =
                    (origCenter + (strip.dragCurX - strip.dragStartX)) -
                    uniformW * 0.5f;
                // A pane narrower than one tab at its floor inverts
                // the interval, and std::clamp with lo > hi is
                // undefined rather than merely unhelpful.
                draggedLeftR = std::clamp(
                    draggedLeftR, runLeft,
                    std::max(runLeft, stripRight - uniformW));
                size_t to = model::compute_drop_index(
                    draggedLeftR + uniformW * 0.5f, baseX, slotStride, nTabs);
                // A drag that lands back on its own slot moved
                // nothing. Four pixels of wobble latched "dragging"
                // for the whole gesture, so this is what an ordinary
                // click on another pane's tab usually is; treating
                // it as a reorder left the tab and transcript where
                // they were. A drag to another slot still never
                // switches.
                if (to == from) {
                    wasClick = true;
                } else {
                    model::reorder_tab(strip, run.start + from, run.start + to);
                    // The document takes the new order now. Leaving it
                    // in tabOrder alone meant the next materialisation
                    // that didn't sync first -- a thread opened in a
                    // cell, a repair -- quietly put the tab back.
                    model::sync_layout_from_ui(strip, app);
                    ctx.mouse.just_pressed = false;
                }
            } else if (strip.dragging && from < nTabs && nTabs == 1) {
                wasClick = true;  // nowhere valid to drop a lone tab
            }
            if (wasClick && from < nTabs) {
                strip.selectionAnchorId = draggedId;
                // Pure click (moved < threshold): preserve click-to-focus, and
                // treat a click on the tab you are already reading as the
                // second look that keeps it.
                auto o = EntityHelper::getEntityForID(strip.dragCandidate);
                if (o.valid() && o->has<Tab>()) {
                    // A click on the tab you are already on is normally the
                    // second look that KEEPS it -- but if the reader has
                    // since gone somewhere that is not a conversation (a
                    // shelf view), that same click is how they come back,
                    // and keep_tab alone would leave them looking at Home
                    // with the tab still lit.
                    if (o->has<ActiveTab>()) {
                        model::keep_tab(o.asE());
                        // The marker can also be stale about where the
                        // reader is: clicking another pane's body
                        // never moves it, so this tab can carry it
                        // while its pane is unfocused or showing
                        // something else. That click is a way back
                        // too, not only a keep.
                        const int group = o->get<Tab>().group;
                        const bool showing =
                            group >= 0 &&
                            group < static_cast<int>(app.panes.size()) &&
                            app.panes[static_cast<std::size_t>(group)]
                                    .selectedId == o->get<Tab>().sessionId;
                        if (app.view != SmartView::Chat ||
                            group != app.focusedPane || !showing)
                            switch_to_tab(app, o.asE());
                    } else switch_to_tab(app, o.asE());
                }
            }
            if (std::getenv("HANABI_DRAG_LOG"))
                std::fprintf(stderr,
                             "[drag] tab release id=%s dragging=%d at %.0f,%.0f drop=%d own=%d click=%d\n",
                             draggedId.c_str(), (int)strip.dragging, ctx.mouse.pos.x,
                             ctx.mouse.pos.y, (int)drop.kind, (int)ownStrip, (int)wasClick);
            strip.clear_drag();
        }
        // The drop preview: exactly the half a quarter would take, the
        // whole panel for a join, a 2pt line at the strip gap.
        if (runIndex == 0 && strip.dragging && ctx.mouse.left_down &&
            app.view == SmartView::Chat) {
            const model::LayoutDrop drop = held_drop(app, strip, layout, runs);
            if (drop.valid()) {
                const RectangleType pv{static_cast<float>(drop.preview.x),
                                       static_cast<float>(drop.preview.y),
                                       static_cast<float>(drop.preview.width),
                                       static_cast<float>(drop.preview.height)};
                const bool line = drop.kind == model::LayoutDrop::Kind::Strip;
                div(ctx, mk(uiRoot, 8650),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(pv.width), pixels(pv.height)})
                        .with_absolute_position()
                        .with_translate(pv.x, pv.y)
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_render_layer(9)
                        .with_on_draw_fg([pv, line](RectangleType) {
                            if (line) {
                                afterhours::draw_rectangle(pv, theme::accent());
                                return;
                            }
                            theme::Color tint = theme::accent();
                            tint.a = 46;
                            shell::draw_rounded(pv, theme::radius::kWindowFrame, tint);
                            shell::draw_focus_ring(pv, theme::radius::kWindowFrame);
                        })
                        .with_debug_name("tab_split_drop_zone"));
            }
        }

        // ---- Right-click context menu (open) ------------------------------
        // A right-press over a tab opens the per-tab context menu anchored at
        // the cursor. sokol maps mouse button 1 == right. (Rendered + acted on
        // below; dismissed on any left-click that isn't on a menu item.)
        if (ctx.mouse.right_just_pressed && nTabs > 0) {
            for (size_t i = 0; i < nTabs; ++i) {
                const float px = baseX + slotStride * static_cast<float>(i);
                const auto span = model::visible_tab_span(px, uniformW, runLeft, stripRight);
                if (!span.visible) continue;
                if (afterhours::ui::is_mouse_inside(
                        ctx.mouse.pos,
                        RectangleType{span.x, tabY, span.width, tabH})) {
                    // A repeat press on the SAME tab while its native menu
                    // tracks is not a re-open (AppKit has the pointer; the
                    // press edge sokol sees is the one that opened it, or a
                    // release/press pair it observed late) -- leave the menu.
                    const auto pressedTab = EntityHelper::getEntityForID(ids[i]);
                    const std::string pressedScope =
                        pressedTab.valid() && pressedTab->has<Tab>()
                            ? "tab:" + pressedTab->get<Tab>().sessionId
                            : std::string();
                    if (strip.nativeMenu.open() && !pressedScope.empty() &&
                        strip.nativeMenu.scope == pressedScope) {
                        if (std::getenv("HANABI_NATIVE_MENU_LOG"))
                            std::fprintf(stderr, "[native-menu] tab right-press repeated on %s while tracking: ignored\n",
                                         strip.nativeMenu.scope.c_str());
                        break;
                    }
                    // A re-open on ANOTHER tab while a native menu tracks:
                    // cancel the old one; its close is a stale result.
                    if (strip.nativeMenu.open()) {
                        if (std::getenv("HANABI_NATIVE_MENU_LOG"))
                            std::fprintf(stderr, "[native-menu] tab menu re-opened on another tab: cancelling %s\n",
                                         strip.nativeMenu.scope.c_str());
                        hanabi::native_menu::cancel(strip.nativeMenu.generation);
                    }
                    strip.nativeMenu.clear();
                    strip.menuNativeTried = false;
                    strip.menuOpen = true;
                    strip.menuTabId = ids[i];
                    if (auto o = EntityHelper::getEntityForID(ids[i]);
                        o.valid() && o->has<Tab>())
                        strip.menuSessionId = o->get<Tab>().sessionId;
                    strip.menuX = ctx.mouse.pos.x;
                    strip.menuY = ctx.mouse.pos.y;
                    // A right-press must not also start a drag.
                    strip.clear_drag();
                    break;
                }
            }
        }

        // ---- Middle-click closes a tab (browser convention) ---------------
        // sokol/raylib maps mouse button 2 == middle. A middle-press over any
        // tab closes THAT tab (not just the active one), like every browser.
        if (afterhours::input::is_mouse_button_pressed(2) && nTabs > 0) {
            for (size_t i = 0; i < nTabs; ++i) {
                const float px = baseX + slotStride * static_cast<float>(i);
                const auto span = model::visible_tab_span(px, uniformW, runLeft, stripRight);
                if (!span.visible) continue;
                if (afterhours::ui::is_mouse_inside(
                        ctx.mouse.pos,
                        RectangleType{span.x, tabY, span.width, tabH})) {
                    auto o = EntityHelper::getEntityForID(ids[i]);
                    if (o.valid() && o->has<Tab>())
                        model::request_close(strip, app, o->get<Tab>().sessionId, model::CloseIntent::Aimed);
                    strip.clear_drag();  // a middle-press must not start a drag
                    break;
                }
            }
        }

        // Recompute after a possible reorder (tabOrder / index may have moved).
        const bool dragging = strip.dragging && strip.has_drag_candidate();
        const size_t dragFrom =
            dragging ? index_of(strip.dragCandidate) : ids.size();
        // While dragging, the dragged tab's live center-x (clamped to strip).
        float draggedLeft = 0.0f;
        size_t dropIndex = dragFrom;
        if (dragging && dragFrom < ids.size()) {
            float origCenter = baseX + slotStride * static_cast<float>(dragFrom) +
                               uniformW * 0.5f;
            float draggedCenter =
                origCenter + (strip.dragCurX - strip.dragStartX);
            // Clamp so the dragged tab never leaves the VISIBLE strip.
            float minLeft = runLeft;
            float maxLeft = std::max(minLeft, stripRight - uniformW);
            draggedLeft = draggedCenter - uniformW * 0.5f;
            draggedLeft = std::clamp(draggedLeft, minLeft, maxLeft);
            dropIndex = model::compute_drop_index(draggedLeft + uniformW * 0.5f,
                                                  baseX, slotStride,
                                                  ids.size());
        }

        auto render_x = [&](size_t i) {
            if (!dragging) return baseX + slotStride * static_cast<float>(i);
            if (i == dragFrom) return draggedLeft;
            size_t slot = i < dragFrom ? i : i - 1;
            if (slot >= dropIndex) ++slot;
            return baseX + slotStride * static_cast<float>(slot);
        };

        for (size_t i = 0; i < ids.size(); ++i) {
            auto tabId = ids[i];
            auto tabOpt = EntityHelper::getEntityForID(tabId);
            if (!tabOpt.valid() || !tabOpt->has<Tab>()) continue;
            auto& tabEntity = tabOpt.asE();
            auto& tab = tabEntity.get<Tab>();
            bool isActive = tabEntity.has<ActiveTab>();
            const bool shownInPane =
                run.group < static_cast<int>(app.panes.size()) &&
                app.panes[static_cast<std::size_t>(run.group)].selectedId == tab.sessionId;
            bool isDragged = dragging && i == dragFrom;
            const bool isPreview = !tab.keptOpen;
            // Bottom-aligned, and the shown tab is taller: it merges into
            // the pane below rather than sitting on the strip as a chip.
            const float ownH = shownInPane ? model::kTabSelectedH : model::kTabUnselectedH;
            const float ownY = tabY + tabH - ownH;

            float tabW = uniformW;
            tabX = render_x(i);
            // Whether the strip had to cut this tab short. A clipped tab keeps
            // its × (clamped inside the edge, deliberately -- a tab you can
            // see is a tab you can close) but gives up its status mark: the
            // mark sits in the LEFT gutter, and on a sliver of a tab it lands
            // beside the previous tab's chrome reading as a stray glyph rather
            // than as that thread's status.
            bool clipped = false;

            // Overflow clipping is an intersection, not a flag. Everything
            // below measures from tabX and tabW -- hover, the fill, the
            // title's padding and budget, the pin, the close -- so both
            // have to be the visible span before any of it runs. Clamping
            // the width on the right while leaving a left-straddling tabX
            // where scrolling put it painted that tab's title over the
            // sidebar. The dragged tab is already clamped fully inside
            // the strip above, so it's never skipped or cut here.
            if (!isDragged) {
                const auto span = model::visible_tab_span(tabX, tabW, runLeft, stripRight);
                if (!span.visible) continue;
                tabX = span.x;
                tabW = span.width;
                clipped = span.clipped();
            }

            const bool flushFirst = shownInPane && i == 0 && !isDragged &&
                                    shell::backdrop_on() &&
                                    stripPadL == model::kTabStripInset && scrollOff == 0.0f;
            if (flushFirst) { tabW += model::kTabStripInset; tabX = r.x; }
            // One separator in the gap, touching neither selected nor hovered.
            if (i > 0 && !shownInPane && !dragging) {
                auto prevOpt = EntityHelper::getEntityForID(ids[i - 1]);
                const bool prevShown = prevOpt.valid() && prevOpt->has<Tab>() &&
                    prevOpt->get<Tab>().sessionId ==
                        app.panes[static_cast<std::size_t>(run.group)].selectedId;
                const float gapX = baseX + slotStride * static_cast<float>(i) - gap * 0.5f;
                const bool nearMouse = ctx.mouse.pos.y >= tabY && ctx.mouse.pos.y < tabY + tabH &&
                                       ctx.mouse.pos.x > gapX - uniformW && ctx.mouse.pos.x < gapX + uniformW;
                if (!prevShown && !nearMouse && gapX > runLeft && gapX < stripRight) {
                    const float sepH = theme::geometry::tabs::kInactiveSeparatorH;
                    div(ctx, mk(uiRoot, 9400 + static_cast<int>(i) + idBase),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(1), pixels(sepH)})
                            .with_absolute_position()
                            .with_translate(gapX, ownY + (ownH - sepH) * 0.5f)
                            .with_custom_background(tab_colors::tab_separator())
                            .with_roundness(0.0f)
                            .with_render_layer(6)
                            .with_debug_name("tab_separator"));
                }
            }
            // The dragged tab lifts above the others (higher render layer +
            // its distinct fill), so it visually floats while being moved.
            int baseLayer = isDragged ? 9 : 6;

            bool hovered = (!dragging &&
                            afterhours::ui::is_mouse_inside(
                                ctx.mouse.pos,
                                RectangleType{tabX, tabY, tabW, tabH})) ||
                           isDragged ||
                           // Test-only: force one tab's hover branch (to
                           // capture the hovered-tab styling headlessly).
                           // No-op unless HANABI_TEST_HOVER=tab:<sessionId>.
                           hanabi::test_hooks::force_hover("tab:" +
                                                           tab.sessionId);

            const bool selectedTogether = strip.tab_selected(tab.sessionId);
            afterhours::Color bg =
                shownInPane ? (run.groupSelected ? tab_colors::tab_stage()
                                                 : tab_colors::tab_active())
                : selectedTogether
                    ? theme::over_opacity(theme::accent(), tab_colors::strip_bg(), 0.24)
                : hovered ? tab_colors::tab_silhouette(true)
                          : afterhours::Color{0, 0, 0, 0};
            afterhours::Color txt = shownInPane || selectedTogether
                                        ? tab_colors::tab_text_act()
                                        : tab_colors::tab_text();

            // The shown tab keeps its close; the rest show it on hover,
            // and its slot is only laid out where the tab is wide enough
            // to have one.
            bool showClose = shownInPane || hovered;
            // The thread's status, drawn from the same model and the same ink
            // the sidebar row uses -- a tab that disagreed with the row about
            // the same thread would be a question the reader cannot settle.
            //
            // An IDLE tab draws nothing (`status_shows_on_tab`) -- and only
            // an idle one: a thread that is merely settled can still be Done,
            // which wears the tick. Idle is "nothing to report", which an
            // empty gutter already says, and a mark on every tab would hide
            // the ones that mean something.
            const api::SessionSummary* statusOf =
                app.find_summary(tab.sessionId);
            const ecs::model::StatusGlyph status =
                statusOf != nullptr ? ecs::model::status_glyph(*statusOf)
                                    : ecs::model::StatusGlyph::Idle;
            const bool showStatus =
                statusOf != nullptr && !clipped && uniformW >= model::kTabGlyphShedW &&
                ecs::model::status_shows_on_tab(status);
            // A SURFACE tab carries the surface's own glyph where a
            // conversation carries its status mark -- the reference's
            // Settings chip wears a gear (the reference appSurface.icon, captured at
            // bffecaf6). Same slot, same inset, so the title starts where it
            // would with a mark.
            const bool showSurfaceGlyph =
                !clipped && uniformW >= model::kTabGlyphShedW &&
                model::is_settings_tab(tab.sessionId);
            constexpr float kStatusSlotPx = 14.0f;
            // A pinned tab spends its left gutter on the pin, so the title
            // starts further in. Both numbers are measured off the reference:
            // pin at left+12, title at left+26 (left+12 when unpinned).
            // afterhours' draw_text_in_rect insets every string by a
            // hardcoded 5px margin with no way to zero it (gap #75), so the
            // padding we author is the design inset minus that margin.
            const float kTextMarginPx = 5.0f;
            // 26 / 12, NOT the source's 28 / 10, and the difference is
            // measured rather than conceded -- see FRICTION_LOG.md,
            // `## The tab strip, round four`. Moving both to the reference app's own
            // constants took 01 2.81% -> 2.82% and 02 1.91% -> 1.97%.
            const bool showPreviewPin =
                isPreview && !clipped && uniformW >= model::kTabGlyphShedW;
            const float padL = ((tab.pinned || showPreviewPin) ? 26.0f : 12.0f) - kTextMarginPx +
                               ((showStatus || showSurfaceGlyph) ? kStatusSlotPx : 0.0f);
            float rightReserve =
                showClose ? tab_colors::kChipPadPx + tab_colors::kCloseBoxPx
                          : 8.0f;
            float textRoom = tabW - padL - rightReserve;
            const std::string& fullLabel = model::refresh_tab_label(app, tab);
            const std::string& tabAccessible =
                model::tab_accessible_label(tab, shownInPane, selectedTogether);
            // A sliver of a clipped tab has room for no real character, and
            // `ellipsize` to a budget of one returns the ellipsis alone -- so
            // the strip drew a 3px dash floating in the gap past the last
            // whole tab, which reads as a rendering fault rather than as a
            // truncated title. Below two characters the label is dropped: the
            // tab's fill and its × still say a tab is there.
            constexpr float kMinLabelRoomPx = 14.0f;
            // Measured, not characters at 7px each: that estimate
            // kept about 60% of what a 212pt tab can actually hold,
            // which is why every title read clipped with room beside it.
            // The face comes first, because an unread title is wider in
            // semibold and a preview's italic isn't the upright's width.
            const TitleFace titleType =
                title_face(statusOf, shownInPane, isPreview);
            const std::string labelText =
                textRoom < kMinLabelRoomPx
                    ? std::string()
                    : hanabi::emoji::fit(
                          fullLabel, textRoom - kTextMarginPx,
                          theme::type::ROW,
                          [&titleType](const char* t) {
                              return title_px(t, theme::type::ROW, titleType);
                          });

            // The stripe wears this thread's accent, not the selected
            // pane's and not the app's, and it's resolved here for the
            // same reason the rail is: the closure draws later.
            const auto stripeInk = stripe_ink(
                tab.sessionId, tab_ground(shownInPane, hovered, bg));
            note_join(run.group,
                      RectangleType{tabX + tab_colors::kRasterGrow,
                                    ownY + tab_colors::kRasterGrow,
                                    tabW - tab_colors::kRasterGrow,
                                    ownH - tab_colors::kRasterGrow},
                      shownInPane, isDragged, flushFirst,
                      tab_colors::kTabCorner, theme::radius::kWindowFrame,
                      tab_colors::kTabFootReach);
            const model::TabPadding tabPad = model::tab_padding(
                tabW - tab_colors::kRasterGrow, padL, showClose ? 24.0f : 8.0f);
            auto tabBtn = button(
                ctx, mk(uiRoot, 910 + static_cast<int>(i) + idBase),
                ComponentConfig{}

                    .with_size(
                        ComponentSize{pixels(tabW - tab_colors::kRasterGrow),
                                      pixels(ownH - tab_colors::kRasterGrow)})
                    .with_absolute_position()
                    .with_translate(tabX + tab_colors::kRasterGrow,
                                    ownY + tab_colors::kRasterGrow)
                    .with_transparent_bg()
                    .with_skip_hover_override()
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_padding(Padding{.left = pixels(tabPad.left),
                                          .right = pixels(tabPad.right)})
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(flushFirst ? theme::radius::kWindowFrame
                                                   : tab_colors::kTabCorner)
                    .with_rounded_corners(
                        tab_colors::tab_corners_top_round_bottom_square())
                    .with_border(afterhours::Color{0, 0, 0, 0}, pixels(0.0f))
                    .with_render_layer(baseLayer)
                    .with_on_draw_bg([shownInPane, bg, flushFirst, stripeInk](RectangleType box) {
                        paint_tab(box, bg, stripeInk, shownInPane,
                                  flushFirst, tab_colors::kTabCorner,
                                  theme::radius::kWindowFrame,
                                  tab_colors::kTabFootReach);
                    })
                    // The ACTIVE tab carries a fixed name: "which tab is
                    // current" is a thing tests need to assert, and the accent
                    // bar they used to assert on is gone.
                    .with_debug_name(isActive ? std::string("tab_active")
                                              : ("tab_" + tab.sessionId)));
            hanabi::a11y::set_name(tabBtn.ent(), tabAccessible);
            if (selectedTogether) {
                // The fill alone can read as hover, especially on the shown
                // tab, whose fill doesn't change at all. A ring inside the
                // silhouette says the tab is part of the act below.
                div(ctx, mk(uiRoot, 9650 + static_cast<int>(i) + idBase),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(tabW - tab_colors::kRasterGrow),
                                                 pixels(ownH - tab_colors::kRasterGrow)})
                        .with_absolute_position()
                        .with_translate(tabX + tab_colors::kRasterGrow,
                                        ownY + tab_colors::kRasterGrow)
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_ignore_pointer_events()
                        .with_skip_tabbing(true)
                        .with_render_layer(baseLayer + 3)
                        .with_on_draw_fg([shownInPane, flushFirst,
                                          ink = theme::accent()](RectangleType box) {
                            const float unit = hanabi::viewport::px(1.0f);
                            tab_shape::draw_outline(
                                shape_for(box, shownInPane, flushFirst,
                                          tab_colors::kTabCorner,
                                          theme::radius::kWindowFrame,
                                          tab_colors::kTabFootReach, unit),
                                ink, shell::device_pixel(), 1.5f * unit);
                        })
                        .with_debug_name("tab_selected_" + tab.sessionId));
            }
            // Label as a centered child whose height EQUALS the strip content
            // box (tabH), so the label's own vertical-centering lands the text
            // on the tab's true center instead of fontstash ascent/descent
            // pushing the glyphs low (same recipe as the sidebar chat rows).
            ComponentConfig titleCfg = hanabi::ui::built_config(ComponentConfig{}
                    .with_label(labelText)
                    .with_size(ComponentSize{
                        percent(1.0f), pixels(ownH - tab_colors::kRasterGrow)})
                    .with_transparent_bg()
                    // An unpadded child is NOT unpadded: afterhours applies
                    // Spacing::sm (a fraction of the SCREEN) when every side is
                    // Dim::None, which slid the title right and made the inset
                    // window-size dependent. Zero it explicitly (gap #76).
                    .with_padding(Padding{.top = pixels(0),
                                          .left = pixels(0),
                                          .bottom = pixels(0),
                                          .right = pixels(0)})
                    .with_custom_text_color(txt)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_render_layer(baseLayer)
                    .with_debug_name("tab_label"));
            hanabi::title_emoji::apply(titleCfg, labelText, txt,
                                       titleType.weight);
            div(ctx, mk(tabBtn.ent(), 1),
                wear_title_face(titleCfg, theme::type::ROW, titleType));
            // Pin glyph, DRAWN: the font silently drops a pushpin codepoint
            // (gap #48), so it is a shape in the tab's left gutter.
            //
            // Its ink is NOT the tab's title colour. `TabStrip.swift:506` gives
            // `pin.fill` its own `.foregroundColor(mutedText)` and its own
            // `.opacity(0.7)`, overriding the chip's foreground, so the mark is
            // the same colour whether or not the tab is current -- and the
            // reference agrees to two units on both tabs at once: mutedText
            // (140,140,166) at 0.7 over the inactive fill predicts
            // (105,105,127) and measures (107,107,127); over the active fill it
            // predicts (112,115,143) and measures (114,117,143). A rule out of
            // the source and a constant out of the pixels, landing on each
            // other.
            //
            // What was here passed `txt`, so the active tab's pin came out pure
            // white -- 209 above its own background where the reference is 71.
            // Every pixel of that mark was a diff pixel on brightness alone.
            //
            // The alpha goes to the GPU rather than being resolved here. That
            // is worth stating because the atlas path two functions away has to
            // push its own blend pipeline and says sgl's default has blending
            // off -- so the assumption that a translucent SHAPE needs the same
            // treatment is an easy one, and it is wrong. Probed by drawing this
            // mark both ways and diffing the two captures: pre-composited with
            // `theme::over` and handed straight through, the pixels are
            // identical, because the UI render pass has the blend pipeline
            // loaded (`backends/sokol/backend.h:403`). Straight through, then
            // -- one less thing that has to know what it is sitting on.
            if (tab.pinned) {
                const hanabi::tab_keep_flash::Mark keepMark = hanabi::tab_keep_flash::store().mark(
                    tab.sessionId, hanabi::ui_clock::now_seconds(), hanabi::ui_clock::reduce_motion());
                auto pin =
                    div(ctx, mk(uiRoot, 960 + static_cast<int>(i) + idBase),
                        ComponentConfig{}

                            .with_size(ComponentSize{pixels(10), pixels(12)})
                            .with_absolute_position()
                            .with_translate(tabX + 11.0f,
                                            ownY + (ownH - 12.0f) * 0.5f)
                            .with_transparent_bg()
                            .with_roundness(0.0f)
                            .with_render_layer(baseLayer + 1)
                            .with_on_draw_fg([keepMark](RectangleType rc) {
                                const afterhours::Color rest = tab_colors::pin_ink();
                                const afterhours::Color lit = theme::accent();
                                const float p = keepMark.progress;
                                afterhours::Color ink = rest;
                                ink.r = static_cast<unsigned char>(rest.r + (lit.r - rest.r) * p);
                                ink.g = static_cast<unsigned char>(rest.g + (lit.g - rest.g) * p);
                                ink.b = static_cast<unsigned char>(rest.b + (lit.b - rest.b) * p);
                                ink.a = static_cast<unsigned char>(255.0f * hanabi::tab_keep_flash::opacity_for(keepMark));
                                hanabi::glyph::pin(rc, ink, hanabi::tab_keep_flash::scale_for(keepMark));
                            })
                            .with_debug_name("tab_pin"));
                hanabi::a11y::set_name(pin.ent(), "Pinned tab");
            }

            if (showPreviewPin) {
                // A preview used to say so only in italic, and pinning
                // it lived in a right-click menu. The pin it would earn
                // stands in its own slot at rest, quieter than a real
                // one, and pressing it does the menu's one act.
                auto pin = button(
                    ctx, mk(uiRoot, 970 + static_cast<int>(i) + idBase),
                    ComponentConfig{}

                        .with_size(ComponentSize{pixels(18), pixels(18)})
                        .with_absolute_position()
                        .with_translate(tabX + 7.0f,
                                        ownY + (ownH - 18.0f) * 0.5f)
                        .with_transparent_bg()
                        .with_custom_hover_bg(theme::over_opacity(
                            theme::roles().tab_ink, tab_ground(shownInPane, hovered, bg), 0.12))
                        .with_click_activation(ClickActivationMode::Press)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_corner_radius(5.0f)
                        .with_render_layer(baseLayer + 2)
                        .with_on_draw_fg([hovered](RectangleType rc) {
                            afterhours::Color ink = tab_colors::pin_ink();
                            ink.a = hovered ? 220 : 140;
                            hanabi::glyph::pin(
                                RectangleType{rc.x + 4.0f, rc.y + 3.0f, 10.0f, 12.0f},
                                ink);
                        })
                        .with_debug_name("tab_preview_pin_" + tab.sessionId));
                hanabi::a11y::set_name(pin.ent(), "Pin this preview");
                if (pin) {
                    strip.clear_drag();
                    model::pin_thread_tab(strip, app, tabEntity, true);
                    return;
                }
            }

            // The status mark, in the gutter after the pin. Same slot size and
            // same renderer as the sidebar's row glyph; `bg` is passed because
            // the bang composites its own fringe against what it sits on and
            // the tab's fill differs from the sidebar's.
            if (showSurfaceGlyph) {
                auto sglyph =
                    div(ctx, mk(uiRoot, 980 + static_cast<int>(i) + idBase),
                        ComponentConfig{}

                            .with_size(ComponentSize{pixels(12), pixels(16)})
                            .with_absolute_position()
                            .with_translate(tabX + ((tab.pinned || showPreviewPin) ? 25.0f : 11.0f),
                                            ownY + (ownH - 16.0f) * 0.5f)
                            .with_transparent_bg()
                            .with_roundness(0.0f)
                            .with_render_layer(baseLayer + 1)
                            .with_on_draw_fg(hanabi::icons::draw_fg(
                                "gear", "", shownInPane ? tab_colors::tab_text_act()
                                                     : tab_colors::close_ink(),
                                12.0f))
                            .with_debug_name("tab_glyph_settings"));
                hanabi::a11y::set_name(sglyph.ent(), "Settings");
            }

            if (showStatus) {
                // The loop index alone. A widget's identity is (parent, this
                // index, CALL SITE) -- `hanabi::ui::widget_key` mixes the
                // source location into the hash -- so an index only has to be
                // unique among the widgets THIS line makes, which `i` is for
                // any number of tabs. The 9xx+i offsets on the neighbouring
                // lines buy nothing and imply a cap that does not exist;
                // tests/unit/test_widget_key.cpp pins the rule.
                auto smark =
                    div(ctx, mk(uiRoot, static_cast<int>(i) + idBase),
                        ComponentConfig{}

                            .with_size(ComponentSize{pixels(12), pixels(16)})
                            .with_absolute_position()
                            .with_translate(tabX + ((tab.pinned || showPreviewPin) ? 25.0f : 11.0f),
                                            ownY + (ownH - 16.0f) * 0.5f)
                            .with_transparent_bg()
                            .with_roundness(0.0f)
                            .with_render_layer(baseLayer + 1)
                            .with_on_draw_fg([status, bg,
                                              failed = statusOf->tag == api::ThreadTag::Failed](RectangleType rc) {
                                hanabi::status_mark::draw(rc, status, bg.a == 0 ? tab_colors::strip_bg() : bg, failed);
                            })
                            .with_debug_name("tab_status_" + tab.sessionId));
                hanabi::a11y::set_name(
                    smark.ent(),
                    std::string(ecs::model::status_label(status)));
            }

            // Click-to-focus is now resolved on RELEASE (see the drag-input
            // block above) so a press that turns into a drag doesn't also
            // switch tabs. Nothing to do on press here.

            // Close button (hidden on narrow inactive/unhovered tabs — see
            // showClose above; clamped to the visible strip so the × of a
            // right-edge partial tab never bleeds off the window frame).
            if (showClose) {
                // 14px box, 10px from the chip's trailing edge -- `TabChip`'s
                // `closeButton` frame and its `.padding(.horizontal, 10)`.
                // hanabi had a 16px box 5px in, which centres 4.5px right of
                // where the reference's xmark actually lands.
                float closeW = tab_colors::kCloseBoxPx;
                float closeX = tabX + tabW - tab_colors::kChipPadPx - closeW;
                float closeY = ownY + (ownH - closeW) * 0.5f;
                // Don't draw the × past the visible strip right edge.
                if (closeX + closeW <= stripRight) {
                    bool closeHovered =
                        !dragging &&
                        afterhours::ui::is_mouse_inside(
                            ctx.mouse.pos,
                            RectangleType{closeX, closeY, closeW, closeW});
                    const std::string& closeAccessible =
                        model::tab_close_accessible_label(tab);
                    const auto closeSlop = hanabi::control::grow_to_target(
                        closeX, closeY, closeW, closeW, hanabi::control::kHitFloor);
                    const float chipDX = closeX - closeSlop.x;
                    const float chipDY = closeY - closeSlop.y;
                    const theme::Color chipFill =
                        closeHovered ? tab_colors::close_hover(bg) : bg;
                    const bool working =
                        statusOf != nullptr &&
                        statusOf->state == api::ThreadState::Running;
                    auto closeBtn = button(
                        ctx, mk(uiRoot, 950 + static_cast<int>(i) + idBase),
                        ComponentConfig{}

                            .with_size(ComponentSize{pixels(closeSlop.width),
                                                     pixels(closeSlop.height)})
                            .with_absolute_position()
                            .with_translate(closeSlop.x, closeSlop.y)
                            .with_transparent_bg()
                            .with_custom_hover_bg(
                                afterhours::Color{0, 0, 0, 0})
                            .with_on_draw_bg([chipFill, chipDX, chipDY,
                                              closeW, working](RectangleType box) {
                                if (working) {
                                    // A working tab's close stands on a
                                    // pulsing 16pt accent disc, so the
                                    // one tab doing something isn't the
                                    // quietest thing in the strip.
                                    const double t =
                                        hanabi::ui_clock::reduce_motion()
                                            ? 0.0
                                            : hanabi::ui_clock::now_seconds();
                                    theme::Color disc = theme::accent();
                                    disc.a = static_cast<unsigned char>(
                                        90.0 + 70.0 * (0.5 + 0.5 * std::sin(t * 5.236)));
                                    afterhours::draw_circle_v(
                                        {box.x + chipDX + closeW * 0.5f,
                                         box.y + chipDY + closeW * 0.5f},
                                        8.0f, disc);
                                    return;
                                }
                                afterhours::draw_rectangle_rounded(
                                    RectangleType{box.x + chipDX,
                                                  box.y + chipDY, closeW,
                                                  closeW},
                                    0.2f, 6, chipFill,
                                    std::bitset<4>().set());
                            })
                            .with_custom_text_color(
                                closeHovered ? tab_colors::tab_text_act()
                                             : tab_colors::close_ink())
                            .with_font_size(FontSize::Small)
                            .with_alignment(TextAlignment::Center)
                            .with_justify_content(JustifyContent::Center)
                            .with_align_items(AlignItems::Center)
                            .with_click_activation(ClickActivationMode::Press)
                            .with_roundness(0.2f)
                            .with_render_layer(baseLayer + 1)
                            // Lucide "close" sprite (atlas); \xc3\x97 unicode
                            // fallback. Tint tracks hover the same as the text
                            // color did.
                            .with_on_draw_fg(hanabi::icons::draw_fg(
                                "close", "\xc3\x97",
                                closeHovered ? tab_colors::tab_text_act()
                                             : tab_colors::close_ink(),
                                tab_colors::kCloseGlyphPx,
                                tab_colors::kCloseYBias))
                            // The ACTIVE tab's close carries a fixed name
                            // ("tab_close", what every script means by "the
                            // close button"); the others are named per
                            // session, so a script can close a specific
                            // background tab without depending on order.
                            .with_debug_name(isActive
                                                 ? std::string("tab_close")
                                                 : "tab_close_" + tab.sessionId));
                    hanabi::a11y::set_name(closeBtn.ent(), closeAccessible);
                    if (closeBtn) {
                        strip.clear_drag();
                        const auto outcome =
                            model::request_close(strip, app, tab.sessionId, model::CloseIntent::Aimed);
                        if (std::getenv("HANABI_DUMP"))
                            std::fprintf(stderr, "[f%lu] tab_close pressed: %s outcome=%d tabs_after=%zu view=%d\n",
                                         pointer_state().frame, tab.sessionId.c_str(), static_cast<int>(outcome),
                                         strip.tabOrder.size(), static_cast<int>(app.view));
                        return;
                    }
                }  // closeX in-bounds
            }  // showClose
        }

        // ---- The strip with nothing in it --------------------------------
        // A fresh launch, or the last tab closed: the pane is showing
        // Home (or a shelf view) and the strip used to be an empty black
        // band with a + in the corner, which reads as chrome that failed
        // to load rather than a place the reader can be. The surface on
        // screen gets the shown tab's silhouette and its own name. It
        // isn't a tab -- nothing to close, drag or restore -- so it's a
        // div, and opening a thread replaces it with the real thing.
        if (ids.empty()) {
            const char* surfaceName =
                app.view == SmartView::Blocked  ? "Blocked"
                : app.view == SmartView::Review ? "Review"
                : app.view == SmartView::Starred ? "Starred"
                : app.view == SmartView::Archived ? "Archived"
                : app.view == SmartView::Chat ? "New conversation"
                                               : "Home";
            const float chipW = std::min(180.0f, std::max(0.0f, stripRight - runLeft));
            if (chipW > 48.0f) {
                const afterhours::Color bg = tab_colors::tab_stage();
                note_join(run.group,
                          RectangleType{runLeft + tab_colors::kRasterGrow,
                                        tabY + tab_colors::kRasterGrow,
                                        chipW - tab_colors::kRasterGrow,
                                        tabH - tab_colors::kRasterGrow},
                          true, false, false, tab_colors::kTabCorner,
                          theme::radius::kWindowFrame, tab_colors::kTabFootReach);
                auto chip = div(
                    ctx, mk(uiRoot, 905 + idBase),
                    ComponentConfig{}
                        .with_label(surfaceName)
                        .with_size(ComponentSize{pixels(chipW - tab_colors::kRasterGrow),
                                                 pixels(tabH - tab_colors::kRasterGrow)})
                        .with_absolute_position()
                        .with_translate(runLeft + tab_colors::kRasterGrow,
                                        tabY + tab_colors::kRasterGrow)
                        .with_transparent_bg()
                        .with_custom_text_color(tab_colors::tab_text_act())
                        .with_font_size(theme::type::ROW)
                        .with_alignment(TextAlignment::Left)
                        .with_align_items(AlignItems::Center)
                        .with_text_inset(7.0f, 0.0f)
                        .with_roundness(0.0f)
                        .with_render_layer(6)
                        .with_on_draw_bg([bg](RectangleType box) {
                            paint_tab(box, bg, std::nullopt, true, false,
                                      tab_colors::kTabCorner,
                                      theme::radius::kWindowFrame,
                                      tab_colors::kTabFootReach);
                        })
                        .with_debug_name("tab_strip_surface"));
                hanabi::a11y::set_name(chip.ent(), surfaceName);
            }
        }

        // ---- Edge fades, only where tabs continue past the edge ----------
        // A hard cut looks like the last tab; the fade says the strip goes
        // on. edge_fade::strength already knows the whole rule from the
        // offset -- nothing when everything fits, the far edge alone at
        // either end, both in the middle, easing in over the first few
        // points -- with top/bottom reading left/right here. The ground is
        // the rail's own colour under this pane's scope, taken now because
        // the closure draws after the scope ends. Layer 8 puts a fade over
        // the tabs and their marks and under a dragged tab, which floats.
        {
            const auto fade = hanabi::edge_fade::strength(
                scrollOff, model::compute_content_width(nTabs, uniformW, gap), runW);
            const float fadeW = std::min(hanabi::edge_fade::kFadeH, runW);
            const std::string stripName =
                runIndex == 0 ? std::string("tab_strip")
                              : "tab_strip_" + std::to_string(runIndex + 1);
            const struct { float strength; float x; bool left; } sides[2] = {
                {fade.top, runLeft, true},
                {fade.bottom, stripRight - fadeW, false}};
            for (int side = 0; side < 2; ++side) {
                if (sides[side].strength <= 0.0f || fadeW <= 0.0f) continue;
                theme::Color ground = tab_colors::strip_bg();
                ground.a = hanabi::edge_fade::alpha_for(sides[side].strength, ground.a);
                const bool left = sides[side].left;
                div(ctx, mk(uiRoot, 906 + side + idBase),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(fadeW), pixels(tabH)})
                        .with_absolute_position()
                        .with_translate(sides[side].x, tabY)
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_ignore_pointer_events()
                        .with_skip_tabbing(true)
                        .with_render_layer(8)
                        .with_on_draw_fg([ground, left](RectangleType box) {
                            theme::Color clear = ground;
                            clear.a = 0;
                            afterhours::draw_rectangle_gradient_h(
                                box, left ? ground : clear, left ? clear : ground);
                        })
                        .with_debug_name(stripName + (left ? "_fade_left" : "_fade_right")));
            }
        }

        // ---- Split this panel, beside the + --------------------------------
        //
        // The panel the strip shows goes in half inside a Multiplex,
        // in the rect it already has. It used to take a chord or a
        // context menu to find that out, and both of those cut the
        // window instead. The press only asks: TabFlowSystem does the
        // work before the next frame builds, so this strip never has
        // to finish drawing a layout that changed under it.
        if (!run.selected.empty() && !model::is_empty_cell(run.selected)) {
            const float splitX = r.x + r.width - kNewTabW - kSplitW;
            const bool splitHovered = afterhours::ui::is_mouse_inside(
                ctx.mouse.pos, RectangleType{splitX, tabY, kSplitW, tabH});
            hanabi::control::State splitState;
            splitState.hovered = splitHovered;
            auto splitBtn = button(
                ctx, mk(uiRoot, 967 + idBase),
                hanabi::design::icon(7, splitState, tab_colors::strip_bg())
                    .with_size(ComponentSize{pixels(kSplitW), pixels(tabH)})
                    .with_absolute_position()
                    .with_translate(splitX, tabY)
                    .with_transparent_bg()
                    .with_custom_hover_bg(afterhours::Color{0, 0, 0, 0})
                    .with_on_draw_bg([splitHovered, plateInk = theme::button_hover_on(tab_colors::strip_bg())](RectangleType box) {
                        if (!splitHovered) return;
                        const float plate = hanabi::design::kIconPlate;
                        afterhours::draw_rectangle_rounded(
                            RectangleType{box.x + (box.width - plate) * 0.5f,
                                          box.y + (box.height - plate) * 0.5f, plate, plate},
                            hanabi::design::kRadius / (plate * 0.5f), 6,
                            plateInk, std::bitset<4>().set());
                    })
                    .with_on_draw_fg([ink = splitHovered ? tab_colors::tab_text_act()
                                                         : tab_colors::tab_text()](RectangleType box) {
                        draw_split_glyph(box, ink);
                    })
                    .with_debug_name(runIndex == 0 ? std::string("tab_split_panel")
                                          : "tab_split_panel_" + std::to_string(runIndex + 1)));
            hanabi::a11y::set_name(splitBtn.ent(), "Split panel in half");
            if (splitBtn) {
                app.focusedPane = run.group;
                app.paneFocusPending = run.group;
                app.requestTile = model::TileRequest::SplitRight;
            }
        }

        // ---- New-tab (+) at the far right of the strip --------------------
        // Its own reserved slot (kNewTabW), so however many tabs are open the
        // + is always in the same place. The glyph is a sprite blit, not a
        // typed '+', for the same reason the pin is drawn.
        {
            // The whole column takes the click; only the centred 24 plate
            // lights, which is the design icon button inside a strip.
            const float plusX = r.x + r.width - kNewTabW;
            bool plusHovered = afterhours::ui::is_mouse_inside(
                ctx.mouse.pos, RectangleType{plusX, tabY, kNewTabW, tabH});
            hanabi::control::State plusState;
            plusState.hovered = plusHovered;
            auto plusBtn = button(
                ctx, mk(uiRoot, 968 + idBase),
                hanabi::design::icon(7, plusState, tab_colors::strip_bg())

                    .with_size(ComponentSize{pixels(kNewTabW), pixels(tabH)})
                    .with_absolute_position()
                    .with_translate(plusX, tabY)
                    .with_transparent_bg()
                    .with_custom_hover_bg(afterhours::Color{0, 0, 0, 0})
                    .with_on_draw_bg([plusHovered, plateInk = theme::button_hover_on(tab_colors::strip_bg())](RectangleType box) {
                        if (!plusHovered) return;
                        const float plate = hanabi::design::kIconPlate;
                        afterhours::draw_rectangle_rounded(
                            RectangleType{box.x + (box.width - plate) * 0.5f,
                                          box.y + (box.height - plate) * 0.5f, plate, plate},
                            hanabi::design::kRadius / (plate * 0.5f), 6,
                            plateInk, std::bitset<4>().set());
                    })
                    .with_on_draw_fg(hanabi::icons::draw_fg(
                        "plus", "+",
                        plusHovered ? tab_colors::tab_text_act()
                                    : tab_colors::tab_text(),
                        16.0f, tab_colors::kPlusYBias))
                    .with_debug_name(runIndex == 0 ? std::string("tab_new")
                                          : "tab_new_" + std::to_string(runIndex + 1)));
            hanabi::a11y::set_name(plusBtn.ent(), "New tab");
            if (plusBtn) {
                app.focusedPane = run.group;
                app.paneFocusPending = run.group;
                app.requestNewThread = true;
            }
        }
    }

    // ---- Tabs selected together ---------------------------------------
    // One quiet bar under the strip that owns the selection. It overlays the
    // pane rather than taking room from it, because a range is usually a
    // moment on the way to closing tabs, not a mode worth reflowing a
    // transcript for. Kept tabs count as selected and don't count as
    // closable, and the button says which number it will act on.
    model::prune_tab_selection(strip);
    if (!strip.selectedTabIds.empty() && !strip.menuOpen) {
        int group = -1;
        std::size_t closable = 0;
        for (const std::string& id : strip.selectedTabIds)
            for (const auto tabId : strip.tabOrder) {
                auto opt = EntityHelper::getEntityForID(tabId);
                if (!opt.valid() || !opt->has<Tab>() ||
                    opt->get<Tab>().sessionId != id)
                    continue;
                group = opt->get<Tab>().group;
                if (!opt->get<Tab>().pinned) ++closable;
                break;
            }
        const StripRun* home = nullptr;
        for (const StripRun& run : runs)
            if (run.group == group) home = &run;
        if (home != nullptr) {
            const std::size_t total = strip.selectedTabIds.size();
            const std::string count = std::to_string(total) +
                                      (total == 1 ? " tab selected" : " tabs selected");
            const std::string closeLabel =
                closable == total
                    ? std::string("Close tabs")
                    : "Close " + std::to_string(closable) + " of " +
                          std::to_string(total);
            const float barW = std::min(360.0f, std::max(240.0f, home->rect.width - 16.0f));
            const float barH = 36.0f;
            const float barX = home->rect.x + (home->rect.width - barW) * 0.5f;
            const float barY = home->rect.y + home->rect.height + 8.0f;
            const RectangleType plate{barX, barY, barW, barH};
            auto wrap = div(ctx, mk(uiRoot, 36600),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(barW), pixels(barH)})
                    .with_absolute_position()
                    .with_translate(barX, barY)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(18)
                    .with_on_draw_bg([plate](RectangleType) {
                        shell::draw_shadow(plate, 10.0f, theme::shadow::kPopover);
                        shell::draw_rounded(plate, 10.0f, theme::surface());
                    })
                    .with_debug_name("tab_selection_bar"));
            div(ctx, mk(wrap.ent(), 1),
                ComponentConfig{}
                    .with_label(count)
                    .with_size(ComponentSize{pixels(barW - 190.0f), pixels(barH)})
                    .with_absolute_position()
                    .with_translate(14.0f, 0.0f)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::DESIGN_BUTTON)
                    .with_font_weight(afterhours::colors::FontWeight::Medium)
                    .with_alignment(TextAlignment::Left)
                    .with_align_items(AlignItems::Center)
                    .with_roundness(0.0f)
                    .with_render_layer(19)
                    .with_debug_name("tab_selection_count"));
            auto close = button(ctx, mk(wrap.ent(), 2),
                hanabi::surface::action_button(104.0f, true, 19,
                                               closable == 0
                                                   ? hanabi::control::State{.disabled = true}
                                                   : hanabi::control::State{})
                    .with_label(closeLabel)
                    .with_size(ComponentSize{pixels(104), pixels(28)})
                    .with_absolute_position()
                    .with_translate(barW - 176.0f, 4.0f)
                    .with_font_size(theme::type::DESIGN_BUTTON)
                    .with_justify_content(JustifyContent::Center)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_debug_name("tab_selection_close"));
            hanabi::a11y::set_name(close.ent(),
                                   "Close the selected tabs that aren't kept open");
            auto clear = button(ctx, mk(wrap.ent(), 3),
                hanabi::surface::action_button(60.0f, false, 19)
                    .with_label("Clear")
                    .with_size(ComponentSize{pixels(60), pixels(28)})
                    .with_absolute_position()
                    .with_translate(barW - 66.0f, 4.0f)
                    .with_font_size(theme::type::DESIGN_BUTTON)
                    .with_justify_content(JustifyContent::Center)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_debug_name("tab_selection_clear"));
            if (close && closable > 0) {
                model::close_selected_tabs(strip, app);
                return;
            }
            if (clear) strip.clear_tab_selection();
        }
    }

    resolve_mini_drag(ctx, strip, app, layout, runs);
    render_mini_strips(ctx, uiRoot, strip, app, layout);
    // The zoom's own chrome, over the strips it covers and under every
    // menu: the portal first, then the highlight and the map, which a
    // transition shouldn't hide.
    if (app.view == SmartView::Chat) {
        pane_zoom_views::render_transition(ctx, uiRoot, app);
        pane_zoom_views::render_preview(ctx, uiRoot, app, shellFrame_);
        pane_zoom_views::render_minimap(ctx, uiRoot, app, layout, &strip);
    }

    // ---- Right-click context menu (render + act) ----------------------
    // A small overlay anchored at the right-click cursor with per-tab
    // actions. Drawn on a high render layer so it sits above the strip and
    // content. Dismissed on click-away or after an action.
    if (strip.menuOpen) {
        // Resolve the target tab (it may have been closed since opening).
        auto menuOpt = EntityHelper::getEntityForID(strip.menuTabId);
        if (!menuOpt.valid() || !menuOpt->has<Tab>()) {
            route_orphan_pick(ctx, uiRoot, strip, app);
        } else {
            render_tab_menu(ctx, uiRoot, strip, app, menuOpt.asE());
        }
    }
}

}  // namespace ecs
