// The mini strips and the tab and grid menus.
//
// Part of TabBarSystem, whose declarations and small helpers stay in
// tab_bar_system.h. Its frame is one 1,400-line function, so this split
// can't balance the two units; it does keep a menu edit from rebuilding
// that function.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)

#include "tab_bar_system.h"

namespace ecs {

void TabBarSystem::resolve_mini_drag(UIContext<InputAction>& ctx, TabStripComponent& strip,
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

void TabBarSystem::render_mini_strips(UIContext<InputAction>& ctx, Entity& uiRoot,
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
        // Plus, split, and the grid on the first cell: a cell splits
        // in half where it sits, and its header is where a reader
        // would look for that.
        const float right = card.x + card.width - mini::kToolWidth * 2.0f - toolW;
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
            const auto span = model::visible_tab_span(x, w, left, right);
            if (!span.visible) continue;
            const float clippedX = span.x;
            const float drawW = span.width;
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
            const auto* miniItemEarly = app.layoutDocument.item(id);
            const bool showPreviewPin = miniItemEarly != nullptr &&
                                        miniItemEarly->preview &&
                                        !miniItemEarly->pinned && drawW > 64.0f;
            const model::TabPadding miniPad =
                model::tab_padding(tw, showPreviewPin ? 20.0f : 4.0f, 20.0f);
            auto btn = button(ctx, mk(uiRoot, 32000 + leaf.pane * 100 + static_cast<int>(i)),
                ComponentConfig{}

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
            ComponentConfig titleCfg = hanabi::ui::built_config(ComponentConfig{}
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
                    .with_debug_name("mini_tab_label"));
            hanabi::title_emoji::apply(
                titleCfg, title,
                shown ? tab_colors::tab_text_act() : tab_colors::tab_text(),
                titleType.weight);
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
            if (!isDragged && showPreviewPin) {
                auto pin = button(ctx, mk(uiRoot, 33500 + leaf.pane * 100 + static_cast<int>(i)),
                    ComponentConfig{}

                        .with_size(ComponentSize{pixels(16), pixels(16)})
                        .with_absolute_position()
                        .with_translate(tx + 3.0f, y + (h - 16.0f) * 0.5f)
                        .with_transparent_bg()
                        .with_custom_hover_bg(theme::over_opacity(
                            theme::roles().tab_ink, tab_colors::strip_bg(), 0.12))
                        .with_click_activation(ClickActivationMode::Press)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_corner_radius(4.0f).with_render_layer(8)
                        .with_on_draw_fg([hovered](RectangleType rc) {
                            afterhours::Color ink = tab_colors::pin_ink();
                            ink.a = hovered ? 220 : 140;
                            hanabi::glyph::pin(
                                RectangleType{rc.x + 3.0f, rc.y + 2.0f, 10.0f, 12.0f},
                                ink);
                        })
                        .with_debug_name("mini_tab_preview_pin_" + id));
                hanabi::a11y::set_name(pin.ent(), "Pin this preview");
                if (pin) {
                    strip.clear_drag();
                    model::sync_layout_from_ui(strip, app);
                    if (!model::is_surface_tab(id)) {
                        app.apply_starred(id, true);
                        Settings::get().set_starred(id, true);
                        app.queue_pin_write(id, true);
                    }
                    model::layout_set_pinned(app.layoutDocument, id, true);
                    model::materialize_layout(strip, app);
                    return;
                }
            }
            if (!isDragged && (shown || hovered) && drawW > 40.0f) {
                auto close = button(ctx, mk(uiRoot, 33000 + leaf.pane * 100 + static_cast<int>(i)),
                    ComponentConfig{}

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
                    if (model::layout_close(app.layoutDocument, id)) {
                        model::note_reader_close(app);
                        model::materialize_layout(strip, app);
                    }
                    return;
                }
            }
        }
        if (leaf.first_in_group) {
            const float gx = card.x + card.width - mini::kToolWidth * 3.0f;
            auto grid = button(ctx, mk(uiRoot, 34000 + leaf.pane),
                ComponentConfig{}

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
        if (!model::is_empty_cell(leaf.selected) && !leaf.selected.empty()) {
            auto split = button(ctx, mk(uiRoot, 34500 + leaf.pane),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(mini::kToolWidth), pixels(mini::kStripHeight)})
                    .with_absolute_position()
                    .with_translate(card.x + card.width - mini::kToolWidth * 2.0f, card.y)
                    .with_transparent_bg()
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.0f).with_render_layer(7)
                    .with_on_draw_fg([ink = tab_colors::tab_text()](RectangleType box) {
                        draw_split_glyph(box, ink);
                    })
                    .with_debug_name("mini_split_panel_" + std::to_string(leaf.pane)));
            hanabi::a11y::set_name(split.ent(), "Split panel in half");
            if (split) {
                app.focusedPane = leaf.pane;
                app.paneFocusPending = leaf.pane;
                app.requestTile = model::TileRequest::SplitRight;
            }
        }
        auto plus = button(ctx, mk(uiRoot, 35000 + leaf.pane),
            ComponentConfig{}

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

void TabBarSystem::render_grid_menu(UIContext<InputAction>& ctx, Entity& uiRoot,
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
    app.gridMenuOpen = true;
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

void TabBarSystem::render_tab_menu(UIContext<InputAction>& ctx, Entity& uiRoot,
                     TabStripComponent& strip, AppComponent& app,
                     Entity& tabEntity) {
    const auto& tab = tabEntity.get<Tab>();
    const std::string keepId = tab.sessionId;
    // A surface tab (Settings, a page) is a tab, not a conversation: its
    // menu is the Close group and "Keep Tab Open", with no session block
    // at all. The layout verbs are here too, because a page splits and
    // multiplexes exactly as readily as a conversation and a drag
    // shouldn't be the only way to find that out.
    const bool isSurface = model::is_surface_tab(keepId);

    enum Act {
        CloseTab, CloseOthers, CloseRight, CloseAll, Divider, Rename, RenameTab,
        ResetTabName, DuplicateTab, CopyTitle,
        CopyWeblink, CopyDeeplink, CopyId, OpenWeb, ExportClipboard, Halt, HaltSubtree,
        Resume, Pin, Mute, Snooze, Archive, ArchiveClose, Split, Multiplex, Ungroup,
        DeleteChat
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
    add("Close All Tabs", "tab_menu_close_all", CloseAll,
        model::closable_in_strip(strip, keepId) == 0);
    items.push_back(hanabi::surface::MenuItem::divider("tab_menu_divider"));
    actions.push_back(Divider);
    if (isSurface) {
        // The reference's surface-tab menu (TabStrip.swift, the
        // `else` of `if tab.isConversation`) carries "Keep Tab Open" /
        // "Stop Keeping Open" and none of the session block. It does not
        // say "Pin" on purpose: Pin is the thread word, and a surface can
        // never reach the shelf. Hanabi's own layout rows ride under it,
        // the same words a conversation gets. A kind this build can't draw
        // and an empty cell get neither: the model would move them, but
        // offering to arrange a hole in a grid isn't a verb anybody meant.
        add(tab.pinned ? "Stop Keeping Open" : "Keep Tab Open", "tab_menu_keep",
            Pin, false, false, tab.pinned ? "unkeep" : "keep");
        if (model::can_duplicate_panel_tab(keepId))
            add("Duplicate Tab", "tab_menu_duplicate", DuplicateTab);
        if (model::can_rename_panel_tab(keepId)) {
            add("Rename Tab\xe2\x80\xa6", "tab_menu_rename_tab", RenameTab);
            if (!model::layout_tab_name(app.layoutDocument, keepId).empty())
                add("Reset Tab Name", "tab_menu_reset_tab_name", ResetTabName);
        }
        const auto surface = model::surface_of(keepId);
        if ((surface &&
             model::surface_presentation(*surface) == model::Presentation::Tab) ||
            model::is_group_tab(keepId)) {
            items.push_back(hanabi::surface::MenuItem::divider("tab_menu_divider_layout"));
            actions.push_back(Divider);
            add("Split Panel in Half", "tab_menu_split", Split);
            if (model::is_group_tab(keepId))
                add("Ungroup Multiplex", "tab_menu_ungroup", Ungroup);
            else
                add("Convert to Multiplex", "tab_menu_multiplex", Multiplex);
        }
    } else {
        // The reference's groups, for the actions Hanabi implements:
        // Close trio | Rename | Copy Title / link / Session ID / Open in
        // Web | Export | Halt | Pin, Mute, Snooze | Open in split | Archive
        // last. Each divider takes an `actions` slot so a row's index
        // stays its action's index.
        const auto divider = [&](const char* name) {
            items.push_back(hanabi::surface::MenuItem::divider(name));
            actions.push_back(Divider);
        };
        const bool providerChat = api::chat_provider::is_id(keepId);
        const api::Client* owner = app.client_for(keepId);
        add("Rename\xe2\x80\xa6", "tab_menu_rename", Rename,
            !(owner && owner->supports_rename()));
        divider("tab_menu_divider_rename");
        add("Copy Title", "tab_menu_copy_title", CopyTitle);
        const bool webBase = model::has_web_base(app.webBaseUrl);
        if (!providerChat)
            add("Copy Weblink", "tab_menu_copy_weblink", CopyWeblink, !webBase);
        add("Copy Deeplink", "tab_menu_copy_deeplink", CopyDeeplink);
        add("Copy Session ID", "tab_menu_copy_id", CopyId);
        if (!providerChat)
            add("Open in Web", "tab_menu_open_web", OpenWeb, !webBase);
        divider("tab_menu_divider_copy");
        add("Export to Clipboard", "tab_menu_export_clipboard", ExportClipboard,
            app.session_with_messages(keepId) == nullptr);
        divider("tab_menu_divider_export");
        if (const api::Session* attached = app.session_with_messages(keepId);
            attached != nullptr && owner && owner->supports_halt()) {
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
        if (owner && owner->supports_inbox_state()) {
            const auto snoozed = app.snooze_of(keepId);
            items.push_back(hanabi::snooze_menu::to_menu_item<hanabi::surface::MenuItem, hanabi::surface::MenuLeaf>(hanabi::snooze_menu::item(
                snoozed ? std::optional<std::int64_t>(snoozed->snoozed_until) : std::nullopt,
                capture_clock::inbox_now(), "tab_menu_snooze",
                !app.snooze_available() || app.snooze_busy(keepId),
                hanabi::native_snooze_prompt::available())));
            actions.push_back(Snooze);
        }
        divider("tab_menu_divider_pin");
        add("Split Panel in Half", "tab_menu_split", Split);
        // Hanabi's own row rides with Open in split rather than after it
        // on its own: the reference ends this menu with the archive
        // group, and a row the reference doesn't have is no reason for
        // the archive group to stop being last.
        add("Convert to Multiplex", "tab_menu_multiplex", Multiplex);
        divider("tab_menu_divider_archive");
        const bool archivedNow = summary != nullptr && model::is_archived(*summary);
        add(archivedNow ? "Unarchive" : "Archive", "tab_menu_archive", Archive, false, false,
            archivedNow ? "unarchive" : "archive");
        if (!archivedNow)
            add("Archive and Close Tab", "tab_menu_archive_close", ArchiveClose, tab.pinned,
                false, "archive_close");
        if (providerChat)
            add("Delete chat", "tab_menu_delete_chat", DeleteChat, false, true);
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
            case CloseAll:
                model::close_all_in_strip(strip, app, keepId);
                break;
            case DuplicateTab:
                model::duplicate_panel_tab(strip, app, keepId);
                break;
            case RenameTab:
                app.renameOpen = true;
                app.renameSessionId =
                    std::string(model::kRenameTabPrefix) + keepId;
                app.renameDraft = model::tab_label_for(app, keepId);
                app.renameError.clear();
                app.renameSubmit = false;
                break;
            case ResetTabName:
                model::sync_layout_from_ui(strip, app);
                model::layout_rename_tab(app.layoutDocument, keepId, "");
                model::materialize_layout(strip, app, false, false);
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
                        app.find_summary(keepId),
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
            case DeleteChat:
                app.requestDeleteChat = keepId;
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

}  // namespace ecs
