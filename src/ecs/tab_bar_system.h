#pragma once

// VS Code-style closable content tabs across the top of the main pane.
// Each open thread is a Tab entity; the focused one carries an ActiveTab
// marker. Clicking a session row (handled in AppFlowSystem) opens a new tab or
// focuses the existing one; the transcript shows whatever the active tab
// points at. Close (×) removes a tab; Cmd+W closes the active tab.
//
// Mirrors a sibling app/src/ecs/tab_bar_system.h.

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
#include "../core/surface_tabs.h"
#include "../keys.h"
#include "shell_chrome.h"
#include "shell_layout.h"
#include "pane_zoom_views.h"
#include "ui_imports.h"

#include "../ui/accessibility.h"
#include "../ui/context_menu.h"
#include "../ui/edge_fade.h"
#include "../ui/control_state.h"
#include "../ui/design_buttons.h"
#include "pointer_state_system.h"
#include "../util/switch_probe.h"
#include "../ui/icons.h"
#include "../ui/read_cursor.h"
#include "../ui/secondary_surface.h"
#include "../ui/session_theme.h"
#include "thread_look.h"
#include "../ui/status_mark.h"
#include "../ui/title_emoji.h"
#include "../ui/transcript_copy.h"
#include "thread_model.h"

extern "C" void metal_window_drag(int phase);
extern "C" void metal_window_zoom(void);

namespace ecs {

// The strip's palette lives in tab_colors.h so tests can reach it.

// Large methods are defined in tab_bar_unit.cpp and
// tab_bar_menu_unit.cpp; the small helpers stayed here.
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

    // The split button's glyph: one panel with a line down its middle.
    // Drawn rather than taken from the icon atlas, because the atlas
    // has no split and regenerating it for three rectangles would move
    // every other icon's cell.
    static void draw_split_glyph(RectangleType box, theme::Color ink) {
        const float w = 14.0f, h = 12.0f, t = 1.5f;
        const float x = box.x + (box.width - w) * 0.5f;
        const float y = box.y + (box.height - h) * 0.5f;
        afterhours::draw_rectangle(RectangleType{x, y, w, t}, ink);
        afterhours::draw_rectangle(RectangleType{x, y + h - t, w, t}, ink);
        afterhours::draw_rectangle(RectangleType{x, y, t, h}, ink);
        afterhours::draw_rectangle(RectangleType{x + w - t, y, t, h}, ink);
        afterhours::draw_rectangle(
            RectangleType{x + (w - t) * 0.5f, y, t, h}, ink);
    }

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
    static theme::PaneScope thread_scope(const AppComponent& app,
                                         const std::string& id) {
        const hanabi::session_theme::Resolved look =
            hanabi::session_theme::resolve(
                thread_look::choice_for(app, id),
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
    static std::optional<theme::Color> stripe_ink(const AppComponent& app,
                                                  const std::string& id,
                                                  theme::Color ground) {
        // A machine's theme stripes the tab too. That's most of the point
        // of assigning one: the strip says where work runs before you
        // open anything.
        if (thread_look::choice_for(app, id).inherits()) return std::nullopt;
        const theme::PaneScope own = thread_scope(app, id);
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
                                const std::vector<StripRun>& runs) const;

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

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override;


    // A mini tab's release. The document's resolver decides where it lands,
    // the same one an outer tab uses, so a cell's tab can reorder in its own
    // rail, join another cell, split a pane or come back out to an outer
    // strip. None of that existed before: mini tabs were press buttons with
    // no candidate, and the fuzzer only ever dragged outer tabs onto them,
    // so the missing half never showed up as a failure.
    void resolve_mini_drag(UIContext<InputAction>& ctx, TabStripComponent& strip,
                           AppComponent& app, const LayoutComponent& layout,
                           const std::vector<StripRun>& runs);

    // A mini window's strips, straight from the document: 36 high, tabs
    // 30/28 at radius 8, the grid chip on the first strip and a + on each.
    void render_mini_strips(UIContext<InputAction>& ctx, Entity& uiRoot,
                            TabStripComponent& strip, AppComponent& app,
                            const LayoutComponent& layout);

    void render_grid_menu(UIContext<InputAction>& ctx, Entity& uiRoot,
                          TabStripComponent& strip, AppComponent& app);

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
                         Entity& tabEntity);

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
        // The saved window is the first frame, not a reward for a catalog
        // that answered. Tab flow runs ahead of the loader and every UI
        // system, so materialising here puts the panes, their Multiplex
        // cells and their loading states into the frame the reader first
        // sees. A refusal was already covered by waiting for either
        // answer; a whole walk that simply takes a minute was not, because
        // it never becomes an error. The child catalog gets no vote either.
        if (!app.restoreDone) {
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
