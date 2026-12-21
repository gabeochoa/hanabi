#pragma once

// VS Code-style closable content tabs across the top of the main pane.
// Each open thread is a Tab entity; the focused one carries an ActiveTab
// marker. Clicking a session row (handled in AppFlowSystem) opens a new tab or
// focuses the existing one; the transcript shows whatever the active tab
// points at. Close (×) removes a tab; Cmd+W closes the active tab.
//
// Mirrors floatinghotel/src/ecs/tab_bar_system.h.

#include <algorithm>
#include <chrono>
#include <array>
#include <bitset>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <string>

#include "../test_hooks.h"
#include "../util/clipboard.h"
#include "../ui/link_detect.h"
#include "../util/ellipsize.h"
#include "../util/format.h"
#include "../ui/snooze_menu.h"
#include "../native_snooze_prompt.h"
#include "../util/capture_clock.h"
#include "../settings.h"
#include "../util/prof.h"
#include "../util/gfx_resize.h"
#include "pane_geometry.h"
#include "tab_colors.h"
#include "tab_shape.h"
#include "backend_switch.h"
#include "tab_model.h"
#include "tab_keep_flash.h"
#include "ui_clock.h"
#include "../menubar.h"
#include "../resize_drive.h"
#include "../shortcuts.h"
#include "surface_tabs.h"
#include "../keys.h"
#include "shell_chrome.h"
#include "shell_layout.h"
#include "pane_zoom_views.h"
#include "ui_imports.h"

#include "../ui/accessibility.h"
#include "../ui/context_menu.h"
#include "../ui/control_state.h"
#include "../ui/design_buttons.h"
#include "pointer_state_system.h"
#include "../util/switch_probe.h"
#include "../ui/icons.h"
#include "../ui/read_cursor.h"
#include "../ui/secondary_surface.h"
#include "../ui/session_theme.h"
#include "../ui/status_mark.h"
#include "../ui/transcript_copy.h"
#include "thread_model.h"

extern "C" void metal_window_drag(int phase);
extern "C" void metal_window_zoom(void);

namespace ecs {

// The strip's palette lives in tab_colors.h so tests can reach it.

struct TabBarSystem : afterhours::System<UIContext<InputAction>> {
    struct StripRun {
        std::vector<afterhours::EntityID> ids;
        LayoutComponent::Rect rect;       // the strip
        LayoutComponent::Rect card;       // the whole leaf
        std::size_t start = 0;
        int group = 0;
        std::string tabs;
        std::string selected;
        bool groupSelected = false;
        bool firstTop = false;
    };

    // What a tab title says in type, in one place so the outer strip and a
    // mini one can't drift apart: semibold when the tab is shown or unread,
    // and a preview in the chrome family's real italic where this machine
    // has one. Unread is the sidebar row's own reading -- the read cursor
    // behind the thread's last message, with a muted thread never counting
    // -- rather than a second definition. A tab with no thread behind it (a
    // surface, a group) has no cursor, so it isn't unread.
    //
    // `face` comes back empty for an upright title, which is also what a
    // preview gets on a machine with no italic file: upright is honest, a
    // sheared glyph wouldn't be a face at all. The italic base carries its
    // own semibold beside it, so a shown preview doesn't fall back upright
    // for its weight.
    struct TitleFace {
        std::string face;
        afterhours::colors::FontWeight weight =
            afterhours::colors::FontWeight::Regular;
    };
    static TitleFace title_face(const api::SessionSummary* summary,
                                bool shown, bool preview) {
        const bool unread =
            summary != nullptr && !summary->muted &&
            hanabi::read_cursor::unread_count(
                summary->last_seq, Settings::get().get_read_seq(summary->id)) > 0;
        TitleFace out;
        if (preview) out.face = hanabi::fonts::italic_face("");
        if (shown || unread) out.weight = theme::type::EMPHASIS;
        return out;
    }
    // Measure a title in the face and weight it will draw in. Ellipsizing a
    // semibold or italic title with regular upright advances keeps the
    // wrong number of words, and unread tabs are exactly the ones whose
    // titles got wider.
    static float title_px(const char* text, float size, const TitleFace& type) {
        if (!type.face.empty()) {
            const std::string face =
                type.weight == theme::type::EMPHASIS ? type.face + "@semibold"
                                                     : type.face;
            const float width =
                hanabi::fonts::measure_advance_in(face.c_str(), text, size);
            if (width > 0.0f) return width;
        }
        return theme::text_px(text, size, type.weight);
    }
    static ComponentConfig& wear_title_face(ComponentConfig& cfg, float size,
                                            const TitleFace& type) {
        if (type.face.empty())
            cfg.with_font_size(size);
        else
            cfg.with_font(type.face, size);
        return cfg.with_font_weight(type.weight);
    }

    // One thread's own palette, for a strip or a stripe drawn while
    // another pane's is up.
    static theme::PaneScope thread_scope(const std::string& id) {
        const hanabi::session_theme::Resolved look =
            hanabi::session_theme::resolve(
                hanabi::session_theme::parse(Settings::get().get_session_theme(id)),
                theme::chrome_tokens().resolved.dark == false,
                // The app's accent from the store, since the live one may
                // already be another pane's.
                Settings::get().get_accent_choice());
        return theme::PaneScope(look.light ? theme::Mode::Light : theme::Mode::Dark,
                                look.accent, look.palette);
    }

    // A themed chip's diagonals, in that thread's own stripe held to the
    // surface actually underneath them. SessionThemeMark.bar takes the
    // chip's ground for exactly this: a filed stripe clears 3.4:1 on its
    // own tab and rail, and a foreign rail is the one place it can vanish.
    // Both colours arrive resolved because the closure that draws them
    // runs after every pane scope has ended.
    static std::optional<theme::Color> stripe_ink(const std::string& id,
                                                  theme::Color ground) {
        if (Settings::get().get_session_theme(id).empty()) return std::nullopt;
        const theme::PaneScope own = thread_scope(id);
        return tab_colors::stripe_on(theme::roles().stripe, ground);
    }
    // What a tab is standing on, for the ink above: its own fill when it
    // has one, the hover plate composited over the rail, and the rail
    // itself at rest. The gaps between stripes show this surface and
    // nothing else, so it's also the only honest ground to hold them to.
    static theme::Color tab_ground(bool shown, bool hovered,
                                   theme::Color bg) {
        if (shown) return bg;
        return hovered ? tab_colors::tab_hover() : tab_colors::strip_bg();
    }
    // One tab's silhouette in whatever coordinates its box is in. `unit`
    // is one logical point there: 1 while the strip is building, and the
    // capture scale inside a draw closure, whose box arrived scaled.
    static tab_shape::Shape shape_for(RectangleType box, bool shown,
                                      bool flush, float radius,
                                      float flush_radius, float foot,
                                      float unit = 1.0f) {
        return tab_shape::Shape{box.x,
                                box.y,
                                box.width,
                                box.height,
                                (flush ? flush_radius : radius) * unit,
                                radius * unit,
                                shown ? foot * unit : 0.0f,
                                flush,
                                shown};
    }
    // Fill and stripe in one closure, off one shape. The component itself
    // stays transparent: afterhours offers one circular radius for a whole
    // rectangle, and a flush tab needs the frame radius on one corner and
    // the tab radius on the other, with feet the rectangle never had.
    static void paint_tab(RectangleType box, theme::Color bg,
                          std::optional<theme::Color> stripe, bool shown,
                          bool flush, float radius, float flush_radius,
                          float foot) {
        const float unit = hanabi::viewport::px(1.0f);
        const tab_shape::Shape shape = shape_for(
            box, shown, flush, radius, flush_radius, foot, unit);
        tab_shape::draw_fill(shape, bg, shell::device_pixel());
        if (stripe)
            tab_shape::draw_stripe(shape, *stripe, shell::device_pixel(),
                                   unit);
    }
    // Tell the pane below where this tab joins it, unless it's the tab
    // being dragged: a lifted tab isn't standing on the seam, so the ring
    // closes under the slot it left.
    static void note_join(int pane, RectangleType box, bool shown,
                          bool dragged, bool flush, float radius,
                          float flush_radius, float foot) {
        if (!shown || dragged) return;
        const tab_shape::Interval seam = tab_shape::seam(
            shape_for(box, shown, flush, radius, flush_radius, foot));
        shell::note_tab_join(
            shell::TabJoin{pane, box.y + box.height, seam.first, seam.second});
    }

    // How far a wheel delta moves a tab rail, in the direction every
    // scroll view in the app uses. The rail used to subtract the delta
    // outright, so with natural scrolling on a swipe toward the
    // off-screen tabs pushed the offset into its clamp at zero and
    // nothing moved (scroll_prefs.h owns why invert follows the OS).
    // A trackpad's precise deltas arrive divided by ten, so ten pixels
    // a unit tracks the finger; the old code multiplied them by a whole
    // tab slot either way, which sent a gentle swipe past the far end.
    // A notched wheel keeps one tab a detent.
    static float rail_wheel_px(float delta, float notchPx) {
        const float direction = hanabi::should_invert_scroll() ? 1.0f : -1.0f;
        const float speed =
            afterhours::input::get_mouse_wheel_kind() ==
                    afterhours::WheelDeltaKind::Precise
                ? 10.0f
                : notchPx;
        return direction * delta * speed;
    }

    // Mini strips have no RunState of their own (they come straight from
    // the document), so their scroll lives here, keyed by the tabs node.
    struct MiniScroll {
        float x = 0.0f;
        std::string selected;
        std::size_t count = 0;
        float room = -1.0f;
    };
    std::map<std::string, MiniScroll> miniScroll_;

    model::ShellFrame shellFrame_;
    std::string gridMenuGroup_;
    float gridMenuX_ = 0.0f, gridMenuY_ = 0.0f;

    model::ShellFrame build_frame(const AppComponent& app,
                                  const LayoutComponent& layout) const {
        if (const auto* window = app.layoutDocument.live_window())
            return model::shell_frame(
                app.layoutDocument, *window,
                model::LayoutRect{layout.workspace.x, layout.workspace.y,
                                  layout.workspace.width, layout.workspace.height},
                layout.tabStripHeight, 36.0, model::effective_pane_zoom(app));
        return {};
    }

    // A press on a tab handle. The second one inside the double-click
    // window zooms, when that switch is on, and takes the press with it so
    // no drag candidate is left holding a tab the reader just entered.
    bool handle_double_click(AppComponent& app, TabStripComponent& strip,
                             const LayoutComponent& layout, const std::string& id) {
        const double now = hanabi::ui_clock::now_seconds();
        const bool second = strip.lastHandlePressId == id &&
                            strip.lastHandlePressAt >= 0.0 &&
                            now - strip.lastHandlePressAt < 0.4;
        strip.lastHandlePressId = second ? std::string() : id;
        strip.lastHandlePressAt = second ? -1.0 : now;
        return second && pane_zoom_double_click(app, layout, &strip, id);
    }

    std::vector<StripRun> strip_runs(const AppComponent& app, const TabStripComponent& strip,
                                     const LayoutComponent& layout) {
        shellFrame_ = build_frame(app, layout);
        const auto& whole = layout.tabStrip;
        if (app.view != SmartView::Chat || shellFrame_.leaves.empty()) {
            StripRun one{strip.tabOrder, whole, layout.workspace, 0, app.focusedPane};
            one.firstTop = true;
            one.selected = app.pane().selectedId;
            return {one};
        }
        std::vector<StripRun> runs;
        for (const model::ShellLeaf& leaf : shellFrame_.leaves) {
            if (leaf.mini) continue;
            StripRun run;
            run.card = {static_cast<float>(leaf.rect.x), static_cast<float>(leaf.rect.y),
                        static_cast<float>(leaf.rect.width), static_cast<float>(leaf.rect.height)};
            run.rect = {run.card.x, run.card.y, run.card.width, layout.tabStripHeight};
            run.group = leaf.pane;
            run.tabs = leaf.tabs;
            run.selected = leaf.selected;
            run.groupSelected = leaf.group_selected;
            run.firstTop = leaf.first_top;
            for (std::size_t i = 0; i < strip.tabOrder.size(); ++i) {
                auto opt = EntityHelper::getEntityForID(strip.tabOrder[i]);
                if (!opt.valid() || !opt->has<Tab>() || opt->get<Tab>().group != leaf.pane)
                    continue;
                if (run.ids.empty()) run.start = i;
                run.ids.push_back(strip.tabOrder[i]);
            }
            runs.push_back(std::move(run));
        }
        return runs;
    }

    // Where a held tab would land: the document's own resolver over this
    // frame's strips and panels, mini cells included. Quarters split,
    // the middle joins, a strip takes it at the gap.
    model::LayoutDrop held_drop(const AppComponent& app, const TabStripComponent& strip,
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

    static std::vector<afterhours::EntityID> focused_run(const TabStripComponent& strip,
                                                         const AppComponent& app) {
        if (app.groupCount <= 1) return strip.tabOrder;
        std::vector<afterhours::EntityID> run;
        for (const auto id : strip.tabOrder) {
            auto opt = EntityHelper::getEntityForID(id);
            if (opt.valid() && opt->has<Tab>() && opt->get<Tab>().group == app.focusedPane)
                run.push_back(id);
        }
        return run;
    }

    // The focused strip's tab ids when that strip is a Multiplex cell's.
    // Cells have no tab entities, so the chords that walk a strip used to
    // find an empty run and do nothing -- plainly wrong while zoomed into
    // a cell, where that strip is the only one on screen.
    static std::vector<std::string> focused_cell_tabs(const AppComponent& app) {
        std::vector<std::string> out;
        if (app.focusedPane < app.groupCount) return out;
        const auto* window = app.layoutDocument.live_window();
        const model::LayoutNode* tabs =
            window != nullptr
                ? model::layout_find(window->root, app.pane().layoutTabs)
                : nullptr;
        if (tabs == nullptr) return out;
        for (const model::LayoutNode& child : tabs->children)
            out.push_back(model::layout_tab_id(child));
        return out;
    }

    static void switch_cell_tab(AppComponent& app, TabStripComponent& strip,
                                const std::string& id) {
        const int pane = app.focusedPane;
        model::sync_layout_from_ui(strip, app);
        model::layout_select(app.layoutDocument, id);
        model::materialize_layout(strip, app);
        app.focusedPane = pane;
        app.paneFocusPending = pane;
        app.view = SmartView::Chat;
    }

    static constexpr float kSplitDropMargin = 24.0f;

    // Has this gesture travelled far enough to be a drag? Asked on the way
    // out as well as while it's held, because a press and a release can
    // present on consecutive frames with no held frame between them --
    // a fast drag during a slow frame -- and a release that only read the
    // latched flag called that gesture a click and put the tab back.
    static bool drag_travelled(const TabStripComponent& strip) {
        return std::fabs(strip.dragCurX - strip.dragStartX) >
                   TabStripComponent::DRAG_THRESHOLD_PX ||
               std::fabs(strip.dragCurY - strip.dragStartY) > kSplitDropMargin;
    }

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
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

        // ---- Workspaces (kt-4m8b Station layout) -------------------------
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
        // The 20pt band over the tabs drags the window; a double-click zooms.
        {
            static bool bandDrag = false;
            static double bandLast = -1.0;
            const RectangleType band{layout.workspace.x, 0.0f, layout.workspace.width,
                                     layout.dragBandH};
            if (ctx.mouse.just_pressed && afterhours::ui::is_mouse_inside(ctx.mouse.pos, band)) {
                const double now = hanabi::ui_clock::now_seconds();
                if (bandLast >= 0.0 && now - bandLast < 0.4) {
                    metal_window_zoom();
                    bandLast = -1.0;
                } else {
                    bandLast = now;
                    bandDrag = true;
                    metal_window_drag(0);
                }
            } else if (bandDrag && ctx.mouse.left_down) {
                metal_window_drag(1);
            } else if (bandDrag) {
                bandDrag = false;
                metal_window_drag(2);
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
                    auto chipBtn = button(
                        ctx, mk(uiRoot, 7100 + static_cast<int>(ci)),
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
            // Room reserved at the right end for the new-tab (+) button, so a full
            // strip of tabs never runs underneath it.
            const float kNewTabW = model::kNewTabColumnW;
            // Right edge the tabs must never cross.
            const float stripRight = r.x + r.width - kNewTabW;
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
            const float runW = std::max(0.0f, r.width - stripPadL - kNewTabW);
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
                        if (app.groupCount > 1) {
                            app.focusedPane = run.group;
                            app.paneFocusPending = run.group;
                        }
                        app.requestNewThread = true;
                    } else {
                        st.lastEmptyPress = now;
                        st.lastEmptyX = ctx.mouse.pos.x;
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
                    float px = baseX + slotStride * static_cast<float>(i);
                    float w = uniformW;
                    // Skip slots entirely outside the visible viewport.
                    if (px + w <= runLeft || px >= stripRight) continue;
                    // Clamp the visible hit rect to the viewport so a press in the
                    // sidebar/beyond-strip gutter doesn't count.
                    float hitX = std::max(px, runLeft);
                    float hitR = std::min(px + w, stripRight);
                    bool inside = afterhours::ui::is_mouse_inside(
                        ctx.mouse.pos,
                        RectangleType{hitX, tabY, hitR - hitX, tabH});
                    if (inside && !over_close(px, w, tab_is_pinned(ids[i]))) {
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
                    float px = baseX + slotStride * static_cast<float>(i);
                    float w = uniformW;
                    if (px + w <= runLeft || px >= stripRight) continue;
                    float hitX = std::max(px, runLeft);
                    float hitR = std::min(px + w, stripRight);
                    if (afterhours::ui::is_mouse_inside(
                            ctx.mouse.pos,
                            RectangleType{hitX, tabY, hitR - hitX, tabH})) {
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
                    float px = baseX + slotStride * static_cast<float>(i);
                    float w = uniformW;
                    if (px + w <= runLeft || px >= stripRight) continue;
                    float hitX = std::max(px, runLeft);
                    float hitR = std::min(px + w, stripRight);
                    if (afterhours::ui::is_mouse_inside(
                            ctx.mouse.pos,
                            RectangleType{hitX, tabY, hitR - hitX, tabH})) {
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

                // Overflow / scroll clipping: skip tabs that are ENTIRELY outside
                // the visible strip (scrolled off either edge). For a tab that
                // straddles the RIGHT edge, clamp its drawn width to the room left
                // so its × never bleeds past the window frame (the ugly old
                // behavior). A tab straddling the LEFT edge renders its right
                // portion (its left is under the sidebar boundary). The dragged tab
                // is already clamped fully inside the strip above, so it's never
                // skipped/clamped here.
                if (!isDragged) {
                    if (tabX + tabW <= runLeft || tabX >= stripRight) continue;
                    if (tabX + tabW > stripRight) {
                        tabW = stripRight - tabX;
                        clipped = true;
                    }
                    if (tabX < runLeft) clipped = true;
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

                afterhours::Color bg =
                    shownInPane ? (run.groupSelected ? tab_colors::tab_stage()
                                                     : tab_colors::tab_active())
                    : hovered ? tab_colors::tab_silhouette(true)
                              : afterhours::Color{0, 0, 0, 0};
                afterhours::Color txt = shownInPane ? tab_colors::tab_text_act()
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
                // Settings chip wears a gear (PuffinSurface.icon, captured at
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
                // `## The tab strip, round four`. Moving both to Puffin's own
                // constants took 01 2.81% -> 2.82% and 02 1.91% -> 1.97%.
                const float padL = (tab.pinned ? 26.0f : 12.0f) - kTextMarginPx +
                                   ((showStatus || showSurfaceGlyph) ? kStatusSlotPx : 0.0f);
                float rightReserve =
                    showClose ? tab_colors::kChipPadPx + tab_colors::kCloseBoxPx
                              : 8.0f;
                float textRoom = tabW - padL - rightReserve;
                const std::string& fullLabel = model::refresh_tab_label(app, tab);
                const std::string& tabAccessible =
                    model::tab_accessible_label(tab, shownInPane);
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
                        : hanabi::text::fit_to_width(
                              fullLabel, textRoom - kTextMarginPx,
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
                        .with_label(" ")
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
                // Label as a centered child whose height EQUALS the strip content
                // box (tabH), so the label's own vertical-centering lands the text
                // on the tab's true center instead of fontstash ascent/descent
                // pushing the glyphs low (same recipe as the sidebar chat rows).
                ComponentConfig titleCfg = ComponentConfig{}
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
                        .with_debug_name("tab_label");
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
                                .with_label(" ")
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

                // The status mark, in the gutter after the pin. Same slot size and
                // same renderer as the sidebar's row glyph; `bg` is passed because
                // the bang composites its own fringe against what it sits on and
                // the tab's fill differs from the sidebar's.
                if (showSurfaceGlyph) {
                    auto sglyph =
                        div(ctx, mk(uiRoot, 980 + static_cast<int>(i) + idBase),
                            ComponentConfig{}
                                .with_label(" ")
                                .with_size(ComponentSize{pixels(12), pixels(16)})
                                .with_absolute_position()
                                .with_translate(tabX + (tab.pinned ? 25.0f : 11.0f),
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
                                .with_label(" ")
                                .with_size(ComponentSize{pixels(12), pixels(16)})
                                .with_absolute_position()
                                .with_translate(tabX + (tab.pinned ? 25.0f : 11.0f),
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
                                .with_label(" ")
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
                        .with_label(" ")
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


    // A mini tab's release. The document's resolver decides where it lands,
    // the same one an outer tab uses, so a cell's tab can reorder in its own
    // rail, join another cell, split a pane or come back out to an outer
    // strip. None of that existed before: mini tabs were press buttons with
    // no candidate, and the fuzzer only ever dragged outer tabs onto them,
    // so the missing half never showed up as a failure.
    void resolve_mini_drag(UIContext<InputAction>& ctx, TabStripComponent& strip,
                           AppComponent& app, const LayoutComponent& layout,
                           const std::vector<StripRun>& runs) {
        if (!strip.dragMini || !ctx.mouse.just_released) return;
        strip.dragCurX = ctx.mouse.pos.x;
        strip.dragCurY = ctx.mouse.pos.y;
        if (drag_travelled(strip)) strip.dragging = true;
        const std::string id = strip.dragTabId;
        const int pane = strip.dragSourcePane;
        const bool wasShown = strip.dragWasShown;
        const model::LayoutDrop drop =
            strip.dragging && app.view == SmartView::Chat
                ? held_drop(app, strip, layout, runs)
                : model::LayoutDrop{};
        if (std::getenv("HANABI_DRAG_LOG"))
            std::fprintf(stderr, "[drag] mini release id=%s dragging=%d at %.0f,%.0f drop=%d\n",
                         id.c_str(), (int)strip.dragging, ctx.mouse.pos.x, ctx.mouse.pos.y,
                         (int)drop.kind);
        const bool wasDragging = strip.dragging;
        strip.clear_drag();
        if (drop.valid()) {
            model::sync_layout_from_ui(strip, app);
            if (model::layout_apply_drop(app.layoutDocument, id, drop)) {
                model::materialize_layout(strip, app);
                app.view = SmartView::Chat;
                shellFrame_ = build_frame(app, layout);
            }
            ctx.mouse.just_pressed = false;
            return;
        }
        if (wasDragging || pane < 0 || id.empty()) return;
        // A click chooses the tab, on release, the way an outer one does.
        app.focusedPane = pane;
        if (!wasShown) {
            model::sync_layout_from_ui(strip, app);
            model::layout_select(app.layoutDocument, id);
            model::materialize_layout(strip, app);
            app.focusedPane = pane;
            shellFrame_ = build_frame(app, layout);
        }
    }

    // A mini window's strips, straight from the document: 36 high, tabs
    // 30/28 at radius 8, the grid chip on the first strip and a + on each.
    void render_mini_strips(UIContext<InputAction>& ctx, Entity& uiRoot,
                            TabStripComponent& strip, AppComponent& app,
                            const LayoutComponent& layout) {
        const auto* window = app.layoutDocument.live_window();
        if (window == nullptr || app.view != SmartView::Chat) return;
        namespace mini = theme::geometry::tabs::mini;
        for (const model::ShellLeaf& leaf : shellFrame_.leaves) {
            if (!leaf.mini) continue;
            // A mini pane paints from its own theme, the way an outer one
            // does; without this scope a light conversation in a
            // Multiplex kept a dark rail over its light header.
            const theme::PaneScope miniTheme = thread_scope(
                leaf.pane >= 0 && leaf.pane < static_cast<int>(app.panes.size())
                    ? app.panes[static_cast<std::size_t>(leaf.pane)].selectedId
                    : leaf.selected);
            const model::LayoutNode* node = model::layout_find(window->root, leaf.tabs);
            if (node == nullptr) continue;
            const RectangleType card{static_cast<float>(leaf.rect.x), static_cast<float>(leaf.rect.y),
                                     static_cast<float>(leaf.rect.width), static_cast<float>(leaf.rect.height)};
            const RectangleType rail{card.x, card.y, card.width, mini::kStripHeight};
            div(ctx, mk(uiRoot, 30000 + leaf.pane),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(rail.width), pixels(rail.height)})
                    .with_absolute_position().with_translate(rail.x, rail.y)
                    .with_transparent_bg().with_roundness(0.0f).with_render_layer(6)
                    .with_on_draw_bg([rail, fill = tab_colors::strip_bg()](RectangleType) {
                        shell::draw_rounded(rail, theme::radius::kTile, fill);
                    })
                    .with_debug_name("mini_strip_" + std::to_string(leaf.pane)));
            const float toolW = leaf.first_in_group ? mini::kToolWidth : 0.0f;
            const float right = card.x + card.width - mini::kToolWidth - toolW;
            // A mini rail scrolls like an outer one. It used to stop
            // drawing at the right edge, so a tab past it wasn't merely
            // off-screen, it didn't exist to click. Same wheel, same
            // clamping, and the selected tab comes back into view when
            // the selection, count, or room changes.
            const float left = card.x + 9.0f;
            std::vector<float> starts;
            float content = 0.0f;
            float shownLeft = 0.0f, shownRight = 0.0f;
            for (std::size_t i = 0; i < node->children.size(); ++i) {
                const bool shown =
                    model::layout_tab_id(node->children[i]) == leaf.selected;
                const float w = shown ? mini::kSelectedWidth
                                      : mini::kUnselectedWidth;
                starts.push_back(content);
                if (shown) { shownLeft = content; shownRight = content + w; }
                content += w + (i + 1 < node->children.size() ? mini::kSpacing
                                                                : 0.0f);
            }
            const float room = std::max(0.0f, right - left);
            const float maxScroll = std::max(0.0f, content - room);
            MiniScroll& ms = miniScroll_[leaf.tabs];
            if (maxScroll > 0.0f &&
                afterhours::ui::is_mouse_inside(ctx.mouse.pos, rail)) {
                const auto wheel = afterhours::input::get_mouse_wheel_move_v();
                const float delta = wheel.x != 0.0f ? wheel.x : wheel.y;
                if (delta != 0.0f)
                    ms.x += rail_wheel_px(
                        delta, mini::kUnselectedWidth + mini::kSpacing);
            }
            ms.x = model::clamp_scroll(ms.x, maxScroll);
            if (ms.selected != leaf.selected ||
                ms.count != node->children.size() || ms.room != room) {
                if (shownLeft < ms.x)
                    ms.x = shownLeft;
                else if (shownRight > ms.x + room)
                    ms.x = shownRight - room;
                ms.x = model::clamp_scroll(ms.x, maxScroll);
                ms.selected = leaf.selected;
                ms.count = node->children.size();
                ms.room = room;
            }
            for (std::size_t i = 0; i < node->children.size(); ++i) {
                const std::string id = model::layout_tab_id(node->children[i]);
                const bool shown = id == leaf.selected;
                const float w = shown ? mini::kSelectedWidth : mini::kUnselectedWidth;
                const float x = left + starts[i] - ms.x;
                if (x + w <= left || x >= right) continue;
                const float clippedX = std::max(x, left);
                const float drawW = std::min(x + w, right) - clippedX;
                const float h = shown ? mini::kSelectedHeight : mini::kUnselectedHeight;
                const float y = card.y + mini::kStripHeight - h;
                const bool flush = shown && i == 0 && shell::backdrop_on() &&
                                   ms.x == 0.0f;
                const float tx = flush ? card.x : clippedX;
                const float tw = flush ? drawW + 9.0f : drawW;
                const bool hovered = afterhours::ui::is_mouse_inside(
                    ctx.mouse.pos, RectangleType{clippedX, y, drawW, h});
                const theme::Color bg = shown ? tab_colors::tab_active()
                                        : hovered ? tab_colors::tab_silhouette(true)
                                                  : theme::Color{0, 0, 0, 0};
                if (i > 0 && !shown && !hovered && x > left &&
                    model::layout_tab_id(node->children[i - 1]) != leaf.selected) {
                    const float sepH = theme::geometry::tabs::kInactiveSeparatorMiniH;
                    div(ctx, mk(uiRoot, 31000 + leaf.pane * 100 + static_cast<int>(i)),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(1), pixels(sepH)})
                            .with_absolute_position()
                            .with_translate(x - mini::kSpacing * 0.5f, y + (h - sepH) * 0.5f)
                            .with_custom_background(tab_colors::tab_separator())
                            .with_roundness(0.0f).with_render_layer(6)
                            .with_debug_name("mini_tab_separator"));
                }
                // A press records a candidate; the release decides whether
                // it was a click or a drag. The close mark keeps its own
                // press, and an empty cell has nothing to drag.
                const bool overClose =
                    (shown || hovered) && drawW > 40.0f &&
                    afterhours::ui::is_mouse_inside(
                        ctx.mouse.pos, RectangleType{tx + tw - 20.0f,
                                                     y + (h - 14.0f) * 0.5f, 14.0f, 14.0f});
                if (ctx.mouse.just_pressed && !strip.has_drag_candidate() && hovered &&
                    !overClose && !model::is_empty_cell(id) &&
                    !handle_double_click(app, strip, layout, id)) {
                    strip.dragMini = true;
                    strip.dragTabId = id;
                    strip.dragSourcePane = leaf.pane;
                    strip.dragWasShown = shown;
                    strip.dragStartX = strip.dragCurX = ctx.mouse.pos.x;
                    strip.dragStartY = strip.dragCurY = ctx.mouse.pos.y;
                    strip.dragging = false;
                    if (std::getenv("HANABI_DRAG_LOG"))
                        std::fprintf(stderr, "[drag] mini candidate %s pane=%d at %.0f,%.0f\n",
                                     id.c_str(), leaf.pane, ctx.mouse.pos.x, ctx.mouse.pos.y);
                }
                const bool isDragged =
                    strip.dragMini && strip.dragging && strip.dragTabId == id;
                const float drawX =
                    tx + (isDragged ? strip.dragCurX - strip.dragStartX : 0.0f);
                const float drawY =
                    y + (isDragged ? strip.dragCurY - strip.dragStartY : 0.0f);
                const std::string title = model::tab_label_for(app, id);
                const auto stripeInk =
                    stripe_ink(id, tab_ground(shown, hovered, bg));
                note_join(leaf.pane, RectangleType{drawX, drawY, tw, h},
                          shown, isDragged, flush,
                          theme::radius::kTabMini, theme::radius::kTile,
                          mini::kFootReach);
                // A clipped mini tab can be a 2pt sliver; it can't carry
                // the whole tab's 24pt of padding (tab_model.h).
                const model::TabPadding miniPad =
                    model::tab_padding(tw, 4.0f, 20.0f);
                auto btn = button(ctx, mk(uiRoot, 32000 + leaf.pane * 100 + static_cast<int>(i)),
                    ComponentConfig{}
                        .with_label(" ")
                        .with_size(ComponentSize{pixels(tw), pixels(h)})
                        .with_absolute_position().with_translate(drawX, drawY)
                        .with_transparent_bg()
                        .with_skip_hover_override()
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_align_items(AlignItems::Center)
                        .with_padding(Padding{.left = pixels(miniPad.left),
                                              .right = pixels(miniPad.right)})
                        .with_click_activation(ClickActivationMode::Press)
                        .with_corner_radius(flush ? theme::radius::kTile : 8.0f)
                        .with_rounded_corners(tab_colors::tab_corners_top_round_bottom_square())
                        .with_render_layer(isDragged ? 9 : 6)
                        .with_on_draw_bg([shown, bg, flush, stripeInk](RectangleType box) {
                            paint_tab(box, bg, stripeInk, shown, flush,
                                      theme::radius::kTabMini,
                                      theme::radius::kTile,
                                      theme::geometry::tabs::mini::kFootReach);
                        })
                        .with_debug_name("mini_tab_" + id));
                // The mini ladder's own title size, not the outer strip's
                // and not the mini window's text factor: this strip is
                // chrome, so the factor the pane below takes doesn't reach
                // it. The document carries the preview mark for a cell's
                // tabs, which have no tab entity here.
                const auto* miniItem = app.layoutDocument.item(id);
                const TitleFace titleType = title_face(
                    app.find_summary(id), shown,
                    miniItem != nullptr && miniItem->preview);
                ComponentConfig titleCfg = ComponentConfig{}
                        .with_label(title)
                        .with_size(ComponentSize{percent(1.0f), pixels(h)})
                        .with_transparent_bg()
                        .with_padding(Padding{.top = pixels(0), .left = pixels(0),
                                              .bottom = pixels(0), .right = pixels(0)})
                        .with_custom_text_color(shown ? tab_colors::tab_text_act()
                                                      : tab_colors::tab_text())
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_roundness(0.0f).with_render_layer(6)
                        .with_debug_name("mini_tab_label");
                div(ctx, mk(btn.ent(), 1),
                    wear_title_face(titleCfg, theme::type::MINI_TAB_TITLE,
                                    titleType));
                if (btn && !(strip.dragMini && strip.dragTabId == id)) {
                    // No candidate means this press didn't come from the
                    // pointer -- an accessibility action or the keyboard --
                    // and those choose the tab at once, as they always did.
                    app.focusedPane = leaf.pane;
                    if (!shown) {
                        model::sync_layout_from_ui(strip, app);
                        model::layout_select(app.layoutDocument, id);
                        model::materialize_layout(strip, app);
                        app.focusedPane = leaf.pane;
                    }
                    return;
                }
                if (!isDragged && (shown || hovered) && drawW > 40.0f) {
                    auto close = button(ctx, mk(uiRoot, 33000 + leaf.pane * 100 + static_cast<int>(i)),
                        ComponentConfig{}
                            .with_label(" ")
                            .with_size(ComponentSize{pixels(14), pixels(14)})
                            .with_absolute_position()
                            .with_translate(tx + tw - 20.0f, y + (h - 14.0f) * 0.5f)
                            .with_transparent_bg()
                            .with_click_activation(ClickActivationMode::Press)
                            .with_corner_radius(4.0f).with_render_layer(7)
                            .with_on_draw_fg(hanabi::icons::draw_fg(
                                "close", "\xc3\x97", tab_colors::close_ink(), 8.0f))
                            .with_debug_name("mini_tab_close_" + id));
                    if (close) {
                        strip.clear_drag();
                        model::sync_layout_from_ui(strip, app);
                        if (model::layout_close(app.layoutDocument, id))
                            model::materialize_layout(strip, app);
                        return;
                    }
                }
            }
            if (leaf.first_in_group) {
                const float gx = card.x + card.width - mini::kToolWidth * 2.0f;
                auto grid = button(ctx, mk(uiRoot, 34000 + leaf.pane),
                    ComponentConfig{}
                        .with_label(" ")
                        .with_size(ComponentSize{pixels(23), pixels(20)})
                        .with_absolute_position()
                        .with_translate(gx + 2.0f, card.y + (mini::kStripHeight - 20.0f) * 0.5f)
                        .with_custom_background(theme::over_opacity(
                            theme::roles().tab_ink, tab_colors::strip_bg(), 0.08))
                        .with_click_activation(ClickActivationMode::Press)
                        .with_corner_radius(6.0f).with_render_layer(7)
                        .with_on_draw_fg(hanabi::icons::draw_fg(
                            "folder_grid", "", tab_colors::tab_text(), 13.0f))
                        .with_debug_name("multiplex_grid_menu"));
                hanabi::a11y::set_name(grid.ent(), "Multiplex grid");
                if (grid) {
                    gridMenuGroup_ = gridMenuGroup_ == leaf.group_tab ? std::string() : leaf.group_tab;
                    gridMenuX_ = gx - 120.0f;
                    gridMenuY_ = card.y + mini::kStripHeight + 4.0f;
                }
            }
            auto plus = button(ctx, mk(uiRoot, 35000 + leaf.pane),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(mini::kToolWidth), pixels(mini::kStripHeight)})
                    .with_absolute_position()
                    .with_translate(card.x + card.width - mini::kToolWidth, card.y)
                    .with_transparent_bg()
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.0f).with_render_layer(7)
                    .with_on_draw_fg(hanabi::icons::draw_fg("plus", "+", tab_colors::tab_text(), 14.0f))
                    .with_debug_name("mini_tab_new"));
            if (plus) {
                app.focusedPane = leaf.pane;
                app.requestNewThread = true;
            }
        }
        render_grid_menu(ctx, uiRoot, strip, app);
    }

    void render_grid_menu(UIContext<InputAction>& ctx, Entity& uiRoot,
                          TabStripComponent& strip, AppComponent& app) {
        if (gridMenuGroup_.empty()) return;
        namespace mx = theme::geometry::multiplex;
        const float side = mx::kGridPickerPadding * 2 + 4 * mx::kGridCell + 3 * mx::kGridGap;
        const RectangleType panel{std::clamp(gridMenuX_, 8.0f,
                                             hanabi::viewport::width() - side - 8.0f),
                                  gridMenuY_, side, side + 34.0f};
        if (ctx.mouse.just_pressed && !afterhours::ui::is_mouse_inside(ctx.mouse.pos, panel)) {
            gridMenuGroup_.clear();
            return;
        }
        div(ctx, mk(uiRoot, 36000),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(panel.width), pixels(panel.height)})
                .with_absolute_position().with_translate(panel.x, panel.y)
                .with_transparent_bg().with_roundness(0.0f).with_render_layer(12)
                .with_on_draw_bg([panel](RectangleType) {
                    shell::draw_shadow(panel, 12.0f, theme::shadow::kPopover);
                    shell::draw_rounded(panel, 12.0f, theme::surface());
                })
                .with_debug_name("grid_picker"));
        // Hover picks the extent, the way a table picker does.
        int hx = 0, hy = 0;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c) {
                const RectangleType cell{panel.x + mx::kGridPickerPadding + c * (mx::kGridCell + mx::kGridGap),
                                         panel.y + mx::kGridPickerPadding + r * (mx::kGridCell + mx::kGridGap),
                                         mx::kGridCell, mx::kGridCell};
                if (afterhours::ui::is_mouse_inside(ctx.mouse.pos, cell)) { hx = c + 1; hy = r + 1; }
            }
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c) {
                const RectangleType cell{panel.x + mx::kGridPickerPadding + c * (mx::kGridCell + mx::kGridGap),
                                         panel.y + mx::kGridPickerPadding + r * (mx::kGridCell + mx::kGridGap),
                                         mx::kGridCell, mx::kGridCell};
                const bool lit = c < hx && r < hy;
                auto btn = button(ctx, mk(uiRoot, 36100 + r * 4 + c),
                    ComponentConfig{}
                        .with_label(" ")
                        .with_size(ComponentSize{pixels(cell.width), pixels(cell.height)})
                        .with_absolute_position().with_translate(cell.x, cell.y)
                        .with_custom_background(lit ? theme::over_opacity(theme::accent(), theme::surface(), 0.25)
                                                    : theme::over_opacity(theme::roles().tab_ink, theme::surface(), 0.08))
                        .with_click_activation(ClickActivationMode::Press)
                        .with_corner_radius(6.0f).with_render_layer(13)
                        .with_debug_name("grid_cell_" + std::to_string(c + 1) + "x" + std::to_string(r + 1)));
                if (btn) {
                    model::sync_layout_from_ui(strip, app);
                    if (model::layout_set_grid(app.layoutDocument, gridMenuGroup_, c + 1, r + 1))
                        model::materialize_layout(strip, app);
                    gridMenuGroup_.clear();
                    return;
                }
            }
        auto ungroup = button(ctx, mk(uiRoot, 36200),
            ComponentConfig{}
                .with_label("Ungroup Multiplex")
                .with_size(ComponentSize{pixels(panel.width - 20.0f), pixels(24)})
                .with_absolute_position().with_translate(panel.x + 10.0f, panel.y + side + 2.0f)
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(theme::surface()))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::DESIGN_BUTTON)
                .with_font_weight(afterhours::colors::FontWeight::Medium)
                .with_alignment(TextAlignment::Left)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f).with_render_layer(13)
                .with_debug_name("grid_ungroup"));
        if (ungroup) {
            model::sync_layout_from_ui(strip, app);
            if (model::layout_ungroup(app.layoutDocument, gridMenuGroup_))
                model::materialize_layout(strip, app);
            gridMenuGroup_.clear();
        }
    }

    void route_orphan_pick(UIContext<InputAction>& ctx, Entity& uiRoot,
                           TabStripComponent& strip, AppComponent& app) {
        if (strip.nativeMenu.open() && !strip.menuSessionId.empty()) {
            const std::string scope = "tab:" + strip.menuSessionId;
            const auto result = hanabi::surface::native_menu_frame(
                ctx, uiRoot, 966, "tab_menu", strip.nativeMenu, scope);
            if (result.activated == hanabi::surface::kNoMenuRow && !result.dismissed &&
                !result.cancelled)
                return;
            if (result.activated != hanabi::surface::kNoMenuRow) {
                const std::string action = strip.nativeMenu.action_of(result.activated, result.activated_child);
                if (action == "archive_close") {
                    app.requestSetArchiveId = strip.menuSessionId;
                    app.requestSetArchiveTo = true;
                } else if (action == "archive" || action == "unarchive") {
                    app.requestToggleArchive = strip.menuSessionId;
                } else if (action == "mute" || action == "unmute") {
                    app.requestToggleMute = strip.menuSessionId;
                } else if (action == hanabi::snooze_menu::kCustomId) {
                    app.requestSnoozeCustom = strip.menuSessionId;
                } else if (const auto pick = hanabi::snooze_menu::parse(action)) {
                    hanabi::inbox_sync::SnoozeRequest req;
                    req.session_id = strip.menuSessionId;
                    req.until = pick->until;
                    app.inbox.request = req;
                }
            }
        }
        strip.close_menu();
        app.menuCursor = {};
    }

    // Renders the tab context menu and handles its item clicks + click-away
    // dismissal. Kept as a member so for_each_with stays readable.
    // The tab's context menu, in the reference's order: the three Close items
    // first (Close Tab, Close Other Tabs, Close Tabs to the Right), a group
    // boundary, then the block every session menu shares (Rename, Copy Title,
    // Copy Weblink, Copy Session ID, Open in Web, Pin/Unpin), then hanabi's
    // one split action. No caption row -- the reference's menu has none --
    // and no "Close all tabs": the reference has no such item. Still OPEN
    // against the reference, and deliberately not faked here: "Move Tab to
    // New Window" (no second window), the four split directions (one split
    // here), "Copy Deeplink" (one link scheme), and the shared block's
    // (survives close-others and close-to-right); the reference's Pin on this
    // menu is the thread's pin, written together with the tab's -- also open.
    //
    // Every action acts on `tabEntity`, the tab the menu was opened on --
    // a background tab as readily as the active one.
    void render_tab_menu(UIContext<InputAction>& ctx, Entity& uiRoot,
                         TabStripComponent& strip, AppComponent& app,
                         Entity& tabEntity) {
        const auto& tab = tabEntity.get<Tab>();
        const std::string keepId = tab.sessionId;
        // A surface tab (Settings) is a tab, not a conversation: its menu is
        // the Close group and "Keep Tab Open" -- the reference's shape -- with
        // no session block at all.
        const bool isSurface = model::is_surface_tab(keepId);

        enum Act {
            CloseTab, CloseOthers, CloseRight, Divider, Rename, CopyTitle,
            CopyWeblink, CopyDeeplink, CopyId, OpenWeb, ExportClipboard, Halt, HaltSubtree,
            Resume, Pin, Mute, Snooze, Archive, ArchiveClose, Split, Multiplex, Ungroup
        };
        std::vector<hanabi::surface::MenuItem> items;
        std::vector<Act> actions;
        std::string haltSubtreeLabel;
        // The action id is the debug name minus its "tab_menu_" prefix, with
        // a toggle's DIRECTION spelled out ("pin" / "unpin", "keep" /
        // "unkeep"): the native menu's pick is resolved by id against the
        // snapshot it opened with, so a Pin picked under the old state cannot
        // unpin a tab someone pinned meanwhile (see render_row_menu).
        const auto add = [&](const char* label, const char* name, Act act,
                             bool disabled = false, bool destructive = false,
                             const char* actionId = nullptr) {
            hanabi::surface::MenuItem m{label, name, destructive, disabled};
            m.action_id = actionId != nullptr ? actionId : std::string(name).substr(9);
            items.push_back(std::move(m));
            actions.push_back(act);
        };
        const std::size_t others = model::closable_others(strip, keepId);
        const std::size_t toRight = model::closable_to_right(strip, keepId);
        add("Close Tab", "tab_menu_close", CloseTab);
        add("Close Other Tabs", "tab_menu_close_others", CloseOthers, others == 0);
        add("Close Tabs to the Right", "tab_menu_close_right", CloseRight,
            toRight == 0);
        items.push_back(hanabi::surface::MenuItem::divider("tab_menu_divider"));
        actions.push_back(Divider);
        if (isSurface) {
            // The reference's surface-tab menu (TabStrip.swift, the
            // `else` of `if tab.isConversation`): after the Close group, ONE
            // item -- "Keep Tab Open" / "Stop Keeping Open" -- and none of
            // the session block. It does not say "Pin" on purpose: Pin is
            // the thread word, and a surface can never reach the shelf.
            add(tab.pinned ? "Stop Keeping Open" : "Keep Tab Open", "tab_menu_keep",
                Pin, false, false, tab.pinned ? "unkeep" : "keep");
            if (model::is_group_tab(keepId))
                add("Ungroup Multiplex", "tab_menu_ungroup", Ungroup);
        } else {
            // The reference's groups, for the actions Hanabi implements:
            // Close trio | Rename | Copy Title / link / Session ID / Open in
            // Web | Pin | Open in split. Each divider takes an `actions`
            // slot so a row's index stays its action's index.
            const auto divider = [&](const char* name) {
                items.push_back(hanabi::surface::MenuItem::divider(name));
                actions.push_back(Divider);
            };
            add("Rename\xe2\x80\xa6", "tab_menu_rename", Rename,
                !(app.client && app.client->supports_rename()));
            divider("tab_menu_divider_rename");
            add("Copy Title", "tab_menu_copy_title", CopyTitle);
            const bool webBase = model::has_web_base(app.webBaseUrl);
            add("Copy Weblink", "tab_menu_copy_weblink", CopyWeblink, !webBase);
            add("Copy Deeplink", "tab_menu_copy_deeplink", CopyDeeplink);
            add("Copy Session ID", "tab_menu_copy_id", CopyId);
            add("Open in Web", "tab_menu_open_web", OpenWeb, !webBase);
            divider("tab_menu_divider_copy");
            add("Export to Clipboard", "tab_menu_export_clipboard", ExportClipboard,
                app.session_with_messages(keepId) == nullptr);
            divider("tab_menu_divider_export");
            if (const api::Session* attached = app.session_with_messages(keepId);
                attached != nullptr && app.client && app.client->supports_halt()) {
                const auto observed = hanabi::halt::Observation::from_state(
                    keepId, attached->halted, attached->halted_by, attached->halted_reason);
                const auto rows = hanabi::halt::rows_for(
                    observed, api::session_may_halt(*attached), attached->sub_agents.size());
                const bool busy = app.halt_in_flight_for(keepId);
                if (rows.resume) add("Resume", "tab_menu_resume", Resume, busy);
                if (rows.halt) add("Halt", "tab_menu_halt", Halt, busy);
                if (rows.halt_subtree) {
                    const std::size_t n = attached->sub_agents.size();
                    haltSubtreeLabel = n == 1 ? std::string("Halt with 1 Sub-agent")
                                              : "Halt with " + std::to_string(n) + " Sub-agents";
                    add(haltSubtreeLabel.c_str(), "tab_menu_halt_subtree", HaltSubtree, busy);
                }
                if (rows.any()) divider("tab_menu_divider_halt");
            }
            add(tab.pinned ? "Unpin" : "Pin", "tab_menu_pin", Pin, false, false,
                tab.pinned ? "unpin" : "pin");
            const api::SessionSummary* summary = app.find_summary(keepId);
            const bool mutedNow = summary != nullptr && summary->muted;
            add(mutedNow ? "Unmute" : "Mute", "tab_menu_mute", Mute, false, false,
                mutedNow ? "unmute" : "mute");
            if (app.client && app.client->supports_inbox_state()) {
                const auto snoozed = app.snooze_of(keepId);
                items.push_back(hanabi::snooze_menu::to_menu_item<hanabi::surface::MenuItem, hanabi::surface::MenuLeaf>(hanabi::snooze_menu::item(
                    snoozed ? std::optional<std::int64_t>(snoozed->snoozed_until) : std::nullopt,
                    capture_clock::inbox_now(), "tab_menu_snooze",
                    !app.snooze_available() || app.snooze_busy(keepId),
                    hanabi::native_snooze_prompt::available())));
                actions.push_back(Snooze);
            }
            divider("tab_menu_divider_pin");
            const bool archivedNow = summary != nullptr && model::is_archived(*summary);
            add(archivedNow ? "Unarchive" : "Archive", "tab_menu_archive", Archive, false, false,
                archivedNow ? "unarchive" : "archive");
            if (!archivedNow)
                add("Archive and Close Tab", "tab_menu_archive_close", ArchiveClose, tab.pinned,
                    false, "archive_close");
            divider("tab_menu_divider_archive");
            add("Open in split", "tab_menu_split", Split);
            add("Convert to Multiplex", "tab_menu_multiplex", Multiplex);
        }

        hanabi::surface::MenuMetrics metrics;
        metrics.width = hanabi::surface::kContextMenuW;
        metrics.header_h = 0.0f;
        // Taken on BOTH arms: on the drawn arm they drive the cursor; on the
        // native arm AppKit owns the keyboard and the intents are discarded
        // (see SidebarSystem::render_row_menu).
        const hanabi::surface::MenuKeys keys = take_menu_keys(app);
        const std::string scope = "tab:" + keepId;
        hanabi::surface::MenuResult result;
        std::string pickedAction;
        if (!strip.menuNativeTried) {
            strip.menuNativeTried = true;
            strip.menuFocusBefore = static_cast<long long>(ctx.focus_id);
            hanabi::surface::native_menu_open(strip.nativeMenu, scope, "tab_menu", items,
                                              strip.menuX, strip.menuY,
                                              static_cast<long long>(ctx.focus_id));
        }
        if (strip.nativeMenu.open()) {
            result = hanabi::surface::native_menu_frame(ctx, uiRoot, 966, "tab_menu",
                                                        strip.nativeMenu, scope);
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = strip.nativeMenu.action_of(result.activated, result.activated_child);
        } else {
            result = hanabi::surface::context_menu(
                ctx, uiRoot, 966, metrics, strip.menuX, strip.menuY, "", "tab_menu",
                items, app.menuCursor, keys);
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = result.activated_action.empty() ? items[result.activated].action_id
                                                               : result.activated_action;
        }

        bool clickedItem = false;
        if (result.activated != hanabi::surface::kNoMenuRow) {
            std::size_t row = hanabi::surface::kNoMenuRow;
            for (std::size_t i = 0; i < items.size(); ++i) {
                if (pickedAction.empty()) break;
                if (items[i].action_id == pickedAction) row = i;
                for (const hanabi::surface::MenuLeaf& leaf : items[i].children)
                    if (!leaf.disabled && leaf.action_id == pickedAction) row = i;
            }
            if (row == hanabi::surface::kNoMenuRow || items[row].disabled) {
                hanabi::surface::drawn_menu_restore_focus(ctx, strip.menuFocusBefore, result.eater_id,
                                                          result.activated_entity);
                strip.close_menu();
                app.menuCursor = {};
                return;
            }
            switch (actions[row]) {
                case CloseTab:
                    model::request_close(strip, app, keepId, model::CloseIntent::Aimed);
                    break;
                case CloseOthers:
                    model::close_others(strip, app, keepId);
                    break;
                case CloseRight:
                    model::close_to_right(strip, app, keepId);
                    break;
                case Rename: {
                    app.renameOpen = true;
                    app.renameSessionId = keepId;
                    const auto* sum = app.find_summary(keepId);
                    app.renameDraft = sum != nullptr ? sum->title : tab.label;
                    app.renameError.clear();
                    app.renameSubmit = false;
                    break;
                }
                case CopyTitle: {
                    const auto* sum = app.find_summary(keepId);
                    hanabi::clipboard::set_text(sum != nullptr ? sum->title
                                                               : tab.label);
                    break;
                }
                case CopyWeblink:
                    if (const std::string url = model::web_url_for(app.webBaseUrl, keepId);
                        !url.empty())
                        hanabi::clipboard::set_text(url);
                    break;
                case CopyDeeplink:
                    hanabi::clipboard::set_text(model::deep_link_for(keepId));
                    break;
                case CopyId:
                    hanabi::clipboard::set_text(keepId);
                    break;
                case OpenWeb:
                    if (const std::string url = model::web_url_for(app.webBaseUrl, keepId);
                        !url.empty())
                        hanabi::links::open(url);
                    break;
                case Pin:
                    if (isSurface) {
                        model::pin_thread_tab(strip, app, tabEntity, !tab.pinned);
                        break;
                    }
                    app.requestSetStarId = keepId;
                    app.requestSetStarTo = !tab.pinned;
                    break;
                case ExportClipboard:
                    if (const auto payload = hanabi::transcript_copy::export_clipboard_payload(
                            app.session_with_messages(keepId),
                            app.find_summary(keepId) ? app.find_summary(keepId)->title
                                                     : std::string_view{},
                            keepId))
                        hanabi::clipboard::set_text(*payload);
                    break;
                case Mute:
                    app.requestToggleMute = keepId;
                    break;
                case Snooze:
                    if (pickedAction == hanabi::snooze_menu::kCustomId) {
                        app.requestSnoozeCustom = keepId;
                    } else if (const auto pick = hanabi::snooze_menu::parse(pickedAction)) {
                        hanabi::inbox_sync::SnoozeRequest req;
                        req.session_id = keepId;
                        req.until = pick->until;
                        app.inbox.request = req;
                    }
                    break;
                case Archive:
                    app.requestToggleArchive = keepId;
                    break;
                case ArchiveClose: {
                    if (model::request_close(strip, app, keepId, model::CloseIntent::Aimed) ==
                        model::CloseOutcome::Refused)
                        break;
                    app.requestSetArchiveId = keepId;
                    app.requestSetArchiveTo = true;
                    break;
                }
                case Split:
                    for (const auto splitTab : strip.tabOrder) {
                        auto splitEntity = EntityHelper::getEntityForID(splitTab);
                        if (!splitEntity.valid() || !splitEntity->has<Tab>() ||
                            splitEntity->get<Tab>().sessionId != keepId)
                            continue;
                        model::split_tab(strip, app, splitTab,
                                         splitEntity->get<Tab>().group + 1,
                                         model::SplitAxis::Horizontal);
                        break;
                    }
                    app.view = SmartView::Chat;
                    break;
                case Multiplex:
                    model::sync_layout_from_ui(strip, app);
                    if (model::layout_convert_to_group(app.layoutDocument, keepId,
                                                       "Multiplex view"))
                        model::materialize_layout(strip, app);
                    app.view = SmartView::Chat;
                    break;
                case Ungroup:
                    model::sync_layout_from_ui(strip, app);
                    if (model::layout_ungroup(app.layoutDocument, keepId))
                        model::materialize_layout(strip, app);
                    break;
                case Halt:
                    app.request_halt(keepId, hanabi::halt::Intent::Halt, app.focusedPane);
                    break;
                case HaltSubtree:
                    app.request_halt(keepId, hanabi::halt::Intent::HaltSubtree, app.focusedPane);
                    break;
                case Resume:
                    app.request_halt(keepId, hanabi::halt::Intent::Resume, app.focusedPane);
                    break;
                case Divider:
                    break;
            }
            clickedItem = true;
        }

        const char* testOverlay = std::getenv("HANABI_TEST_OVERLAY");
        const bool forcedForCapture =
            testOverlay != nullptr && std::string_view(testOverlay) == "tab-menu";
        if (clickedItem || result.cancelled ||
            (result.dismissed && !forcedForCapture)) {
            if (!strip.nativeMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, strip.menuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            strip.close_menu();
            app.menuCursor = {};
        }
    }

    static void open_session_in_tab(TabStripComponent& strip, AppComponent& app,
                                    const std::string& id, bool keep = true,
                                    bool pinned = false, int group = -1) {
        // The one reader-facing door a preview comes through, so it's where
        // the choice belongs. The model below stays free of Settings, which
        // is what lets the headless tab tests link it without the store.
        // Every other caller opens kept already: a restore, a split, the
        // memory ladder.
        //
        // Off keeps a preview that was already open as well. Leaving it
        // marked would let the first glance after the switch goes back on
        // steal a slot the reader has been using as an ordinary tab.
        if (!Settings::get().get_preview_tabs()) {
            keep = true;
            model::keep_every_tab(strip, app);
        }
        model::open_session_in_tab(strip, app, id, keep, pinned, group);
    }

    static void switch_to_tab(AppComponent& app, Entity& newTab) {
        model::switch_to_tab(app, newTab);
    }

};

// Consumes AppComponent::requestOpenTab (a sidebar/digest row click) and turns
// it into an open/focused tab. Runs before the loader so the resulting
// transcript fetch is picked up the same frame.
struct TabFlowSystem : afterhours::System<AppComponent> {
    void for_each_with(Entity&, AppComponent& app, float) override {
        if (auto* groupStrip = find_singleton<TabStripComponent>()) {
            // Before repair, restore or the loader: nothing may read a
            // catalog or a tab from the backend the reader just left.
            backend_switch::drive(*groupStrip, app);
            model::repair_groups(*groupStrip, app);
            const model::TileRequest tile = app.requestTile;
            app.requestTile = model::TileRequest::None;
            if (tile == model::TileRequest::SplitRight)
                model::split_focused(*groupStrip, app, model::SplitAxis::Horizontal);
            else if (tile == model::TileRequest::SplitDown)
                model::split_focused(*groupStrip, app, model::SplitAxis::Vertical);
            else if (tile == model::TileRequest::MovePaneLeft)
                model::move_pane(*groupStrip, app, -1);
            else if (tile == model::TileRequest::MovePaneRight)
                model::move_pane(*groupStrip, app, 1);
        }
        app.groupCountGrown = app.groupCount;
        // Restore persisted tabs once the session list has answered, either
        // way. A refusal is an answer: the reader's window still opens, with
        // the refusal in the panes that tried to attach.
        const bool waitingForSubagents =
            app.subagentSidebarOpen &&
            app.subagentListState != LoadState::Loaded &&
            app.subagentListState != LoadState::Error;
        if (!app.restoreDone &&
            ((app.listState == LoadState::Loaded && !waitingForSubagents) ||
             app.listState == LoadState::Error)) {
            app.restoreDone = true;
            auto* strip = find_singleton<TabStripComponent>();
            // The document was loaded, imported or migrated at launch, and
            // the catalog doesn't get a vote on what's in it. A conversation
            // the list doesn't name may be archived, a child, older than the
            // page that came back, or one this client isn't allowed to
            // attach yet -- none of which says the reader closed it. This
            // pass used to close those tabs, so an imported layout lost
            // exactly the sessions it was pointed at whenever the live
            // backend wouldn't have this app. The pane says why it can't show
            // a conversation; closing the tab stays the reader's move.
            app.layoutDocumentPending = false;
            if (strip != nullptr) model::materialize_layout(*strip, app, true);
            app.restoreTabIds.clear();
            app.restorePinnedIds.clear();
            app.restoreActiveId.clear();
            app.restoreTabLayout.clear();
            app.restoreFocusedPane = 0;
        }

        // ---- The strip follows the focused pane -----------------------
        // Each pane has its own strip, and a tab belongs to one pane. The
        // window's active tab is the one the focused pane shows, so the
        // marker has to follow the focus, or a split leaves it pointing at
        // the pane you are not typing into.
        //
        // Only when the focus lands somewhere the strip can represent: a pane
        // showing a thread with no tab (nothing does that today, but the
        // digest views can) leaves the marker where it was rather than
        // clearing it, because a strip with no active tab reads as broken.
        if (app.splitOpen && !app.pane().selectedId.empty()) {
            auto* activeE = model::active_tab_entity();
            const bool matches =
                activeE != nullptr &&
                activeE->get<Tab>().sessionId == app.pane().selectedId;
            if (!matches) {
                auto* strip2 = find_singleton<TabStripComponent>();
                if (strip2 != nullptr) {
                    for (auto tabId : strip2->tabOrder) {
                        auto o = EntityHelper::getEntityForID(tabId);
                        if (!o.valid() || !o->has<Tab>()) continue;
                        if (o->get<Tab>().sessionId != app.pane().selectedId)
                            continue;
                        if (activeE != nullptr)
                            activeE->removeComponent<ActiveTab>();
                        o->addComponentIfMissing<ActiveTab>();
                        break;
                    }
                }
            }
        }

        if (app.requestOpenTab.empty() && !app.requestSplitOpen.empty() && app.restoreDone) {
            const std::string splitId = app.requestSplitOpen;
            const bool keepFocus = app.requestSplitOpenKeepsFocus;
            app.requestSplitOpen.clear();
            app.requestSplitOpenKeepsFocus = false;
            if (auto* splitStrip = find_singleton<TabStripComponent>())
                model::open_in_split(*splitStrip, app, splitId, keepFocus);
        }
        if (app.requestOpenTab.empty()) return;
        std::string id = app.requestOpenTab;
        if (hanabi::switch_probe::enabled())
            hanabi::switch_probe::probe().begin(
                id,
                static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                              std::chrono::steady_clock::now().time_since_epoch())
                                              .count()),
                pointer_state().frame);
        if (std::getenv("HANABI_DUMP"))
            std::fprintf(stderr, "[f%lu] requestOpenTab consumed: %s keep=%d pane=%d\n",
                         pointer_state().frame, id.c_str(), app.requestOpenTabKeep ? 1 : 0,
                         app.requestOpenTabPane);
        const bool pin = app.requestOpenTabPin;
        const bool keep = app.requestOpenTabKeep || pin;
        int targetPane = app.requestOpenTabPane;
        app.requestOpenTab.clear();
        app.requestOpenTabKeep = false;
        app.requestOpenTabPin = false;
        app.requestOpenTabPane = -1;
        auto* strip = find_singleton<TabStripComponent>();
        if (!strip) return;
        const int originalPane = app.focusedPane;
        const std::string originalId = app.pane().selectedId;
        if (!app.splitOpen || targetPane < 0 || targetPane >= static_cast<int>(app.active_pane_count()))
            targetPane = originalPane;
        app.focusedPane = targetPane;
        TabBarSystem::open_session_in_tab(*strip, app, id, keep);
        if (pin) {
            for (auto tabId : strip->tabOrder) {
                auto tab = EntityHelper::getEntityForID(tabId);
                if (!tab.valid() || !tab->has<Tab>() || tab->get<Tab>().sessionId != id) continue;
                if (!tab->get<Tab>().pinned) model::pin_thread_tab(*strip, app, tab.asE(), true);
                break;
            }
        }
        if (targetPane != originalPane) {
            app.focusedPane = originalPane;
            for (auto tabId : strip->tabOrder) {
                auto tab = EntityHelper::getEntityForID(tabId);
                if (!tab.valid() || !tab->has<Tab>() ||
                    tab->get<Tab>().sessionId != originalId)
                    continue;
                TabBarSystem::switch_to_tab(app, tab.asE());
                break;
            }
        }
    }
};

}  // namespace ecs
