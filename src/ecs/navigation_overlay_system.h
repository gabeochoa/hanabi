#pragma once

// What navigation looks like while it's still takeable back: the recent
// threads under a held modifier, and the place a history swipe would
// land if the fingers lifted now.
//
// Both are drawn from state the command system restates, and neither owns
// any behaviour. The switcher appears the moment the chord lands, with no
// fade to wait out, because a switcher you have to wait to read is slower
// than the tab strip it replaces. It has no click target on purpose:
// Control is down the whole time it's up, and a Control-click is a
// right-click, so a row that invited one would be offering a gesture the
// system has already claimed.

#include <algorithm>
#include <string>

#include "../ui/accessibility.h"
#include "../ui/icons.h"
#include "tab_model.h"
#include "ui_clock.h"
#include "ui_imports.h"

namespace ecs {

struct NavigationOverlaySystem : afterhours::System<UIContext<InputAction>> {
    static constexpr float kPanelW = 440.0f;
    static constexpr float kRowH = 36.0f;
    static constexpr float kHeadH = 34.0f;
    static constexpr int kLayer = 16;

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        if (app == nullptr) return;
        if (app->recentSwitcher.open) switcher(ctx, *app);
        if (app->historySwipe.direction != 0) swipe(ctx, *app);
    }

   private:
    static void switcher(UIContext<InputAction>& ctx, AppComponent& app) {
        const auto& state = app.recentSwitcher;
        Entity& uiRoot = ui_imm::getUIRootEntity();
        const float sw = hanabi::viewport::width();
        const float sh = hanabi::viewport::height();
        const float w = std::min(kPanelW, sw - 16.0f);
        const float h =
            kHeadH + static_cast<float>(state.ids.size()) * kRowH + 8.0f;
        const float x =
            std::clamp((sw - w) * 0.5f, 8.0f, std::max(8.0f, sw - w - 8.0f));
        const float y =
            std::clamp((sh - h) * 0.5f, 8.0f, std::max(8.0f, sh - h - 8.0f));
        auto panel = div(
            ctx, mk(uiRoot, 8360),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(h)})
                .with_absolute_position()
                .with_translate(x, y)
                .with_custom_background(theme::header())
                .with_border(theme::hairline_on(theme::header()), pixels(1.0f))
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_soft_shadow(
                    0.0f, 6.0f, 24.0f,
                    theme::color::to_color(theme::color::kBlack, 0.32))
                .with_corner_radius(10.0f)
                .with_render_layer(kLayer)
                .with_debug_name("recent_switcher"));
        div(ctx, mk(panel.ent(), 1),
            ComponentConfig{}
                .with_label("Recent threads")
                .with_size(ComponentSize{pixels(w - 28.0f), pixels(kHeadH)})
                .with_margin(Margin{.left = pixels(14)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Left)
                .with_render_layer(kLayer)
                .with_debug_name("recent_switcher_head"));

        const std::string here =
            app.panes[static_cast<std::size_t>(state.pane)].selectedId;
        for (std::size_t i = 0; i < state.ids.size(); ++i) {
            const bool selected = static_cast<int>(i) == state.index;
            const std::string title = model::tab_label_for(app, state.ids[i]);
            auto row = div(
                ctx, mk(panel.ent(), 100 + static_cast<int>(i)),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(w - 12.0f), pixels(kRowH)})
                    .with_margin(Margin{.left = pixels(6), .right = pixels(6)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_padding(
                        Padding{.left = pixels(8), .right = pixels(8)})
                    .with_custom_background(
                        selected ? theme::selected_on(theme::header())
                                 : theme::Color{0, 0, 0, 0})
                    .with_corner_radius(6.0f)
                    .with_render_layer(kLayer)
                    .with_debug_name("recent_switcher_row_" + state.ids[i]));
            hanabi::a11y::set_name(
                row.ent(),
                title + (state.ids[i] == here ? ", current thread" : ""),
                hanabi::a11y::Role::Row);
            ComponentConfig label = hanabi::ui::built_config(
                ComponentConfig{}
                    .with_label(title)
                    .with_size(ComponentSize{pixels(w - 12.0f - 16.0f - 64.0f),
                                             pixels(20)})
                    .with_transparent_bg()
                    .with_custom_text_color(selected ? theme::text_primary()
                                                     : theme::text_secondary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_render_layer(kLayer)
                    .with_debug_name("recent_switcher_title_" + state.ids[i]));
            if (selected) label.with_font_weight(theme::type::EMPHASIS);
            div(ctx, mk(row.ent(), 1), label);
            if (state.ids[i] == here)
                div(ctx, mk(row.ent(), 2),
                    ComponentConfig{}
                        .with_label("Current")
                        .with_size(ComponentSize{pixels(64), pixels(16)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_faint())
                        .with_font_size(theme::type::CAPTION)
                        .with_alignment(TextAlignment::Right)
                        .with_render_layer(kLayer)
                        .with_debug_name("recent_switcher_current"));
        }
    }

    static void swipe(UIContext<InputAction>& ctx, AppComponent& app) {
        const auto* layout = find_singleton<LayoutComponent>();
        if (layout == nullptr) return;
        const auto& state = app.historySwipe;
        const auto& main = layout->main;
        const float w = std::min(280.0f, main.width - 24.0f);
        if (w < 120.0f) return;
        const float h = 44.0f;
        // The pill comes in with the fingers and stops when they're far
        // enough to count. Reduce Motion keeps the armed colour and drops
        // the travel, which is the part that was only ever decoration.
        const float travel =
            hanabi::ui_clock::reduce_motion() ? 28.0f : 28.0f * state.progress;
        const bool back = state.direction < 0;
        const float x =
            back ? main.x + travel : main.x + main.width - w - travel;
        const float y = main.y + (main.height - h) * 0.5f;
        Entity& uiRoot = ui_imm::getUIRootEntity();
        auto pill = div(
            ctx, mk(uiRoot, 8370),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(h)})
                .with_absolute_position()
                .with_translate(x, y)
                .with_custom_background(theme::header())
                .with_border(state.armed ? theme::accent()
                                         : theme::hairline_on(theme::header()),
                             pixels(state.armed ? 1.5f : 1.0f))
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(10), .right = pixels(12)})
                .with_soft_shadow(
                    0.0f, 4.0f, 16.0f,
                    theme::color::to_color(theme::color::kBlack, 0.28))
                .with_corner_radius(10.0f)
                .with_render_layer(kLayer)
                .with_debug_name(back ? "history_swipe_back"
                                      : "history_swipe_forward"));
        const theme::Color ink =
            state.armed ? theme::accent() : theme::text_secondary();
        div(ctx, mk(pill.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(18), pixels(20)})
                .with_transparent_bg()
                .with_on_draw_fg([back, ink](RectangleType rc) {
                    // Drawn rather than typed: the UI font has no arrows,
                    // and a missing codepoint paints nothing at all.
                    const float cx = rc.x + rc.width * 0.5f;
                    const float cy = rc.y + rc.height * 0.5f;
                    const float dx = hanabi::viewport::px(4.0f);
                    const float dy = hanabi::viewport::px(7.0f);
                    const float t = hanabi::viewport::px(2.0f);
                    const float tip = back ? cx - dx : cx + dx;
                    const float tail = back ? cx + dx : cx - dx;
                    afterhours::draw_line_ex(afterhours::vec2{tail, cy - dy},
                                             afterhours::vec2{tip, cy}, t, ink);
                    afterhours::draw_line_ex(afterhours::vec2{tip, cy},
                                             afterhours::vec2{tail, cy + dy}, t,
                                             ink);
                })
                .with_render_layer(kLayer)
                .with_debug_name("history_swipe_chevron"));
        const std::string title = model::tab_label_for(app, state.targetId);
        div(ctx, mk(pill.ent(), 2),
            ComponentConfig{}
                .with_label(title)
                .with_size(ComponentSize{pixels(w - 18.0f - 30.0f), pixels(20)})
                .with_margin(Margin{.left = pixels(8)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_render_layer(kLayer)
                .with_debug_name("history_swipe_title"));
        hanabi::a11y::set_name(
            pill.ent(), std::string(back ? "Back to " : "Forward to ") + title,
            hanabi::a11y::Role::None);
    }
};

}  // namespace ecs
