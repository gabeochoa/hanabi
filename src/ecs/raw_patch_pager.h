#pragma once

// The row under a raw patch window (ui/raw_patch.h): where the reader is,
// and the moves that reach every line without scrolling a widget per line
// into existence. One control for the transcript card, the changes panel,
// and the Companion, so the three can't drift into three pagers.
//
// Every move acts in the press listener. A popover dismisses itself
// before its body could read a button's return value (act_on_press.h),
// and the listener is just as correct in the transcript, where the
// callback also re-measures the card. Callbacks must capture state that
// outlives the frame, by value.

#include <cstddef>
#include <functional>
#include <string>

#include "../ui/accessibility.h"
#include "../ui/act_on_press.h"
#include "../ui/raw_patch.h"
#include "ui_imports.h"

namespace ecs::raw_patch_ui {

// A narrow pane gets the label on its own row rather than an ellipsized
// count: "Lines 11,961-12,000 of 12,003" is the one fact this control
// exists to say.
inline float pager_h(float width) { return width >= 460.0f ? 30.0f : 58.0f; }

// `prefix` names the surface in debug names ("diff_raw", "changes_raw",
// "companion_raw"); `layer` is the surface's render layer. `copy` adds a
// Copy patch button where the surface doesn't already have one. A move
// that can't move is drawn disabled rather than removed, so the row
// doesn't rearrange itself under the pointer at either end.
inline void pager(UIContext<InputAction>& ctx, Entity& parent, int id,
                  float width, const hanabi::raw_patch::Window& w,
                  const std::string& prefix, int layer,
                  std::function<void(std::size_t)> go,
                  std::function<void()> copy = nullptr) {
    const bool stacked = width < 460.0f;
    auto outer = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(width), pixels(pager_h(width))})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(layer)
            .with_debug_name(prefix + "_pager"));
    struct Move {
        const char* label;
        const char* name;
        const char* spoken;
        std::size_t to;
        bool enabled;
        float width;
    };
    const Move moves[] = {
        {"First", "first", "First lines of the raw patch", 0, !w.at_start(), 50.0f},
        {"Earlier", "earlier", "Earlier lines of the raw patch", w.earlier(),
         !w.at_start(), 64.0f},
        {"Later", "later", "Later lines of the raw patch", w.later(), !w.at_end(),
         54.0f},
        {"Last", "last", "Last lines of the raw patch", w.last(), !w.at_end(), 48.0f},
    };
    // One page needs no moves at all; four disabled buttons would only
    // say the patch is short, which its label already says.
    const bool onePage = w.at_start() && w.at_end();
    float buttons = copy ? 92.0f : 0.0f;
    if (!onePage)
        for (const Move& m : moves) buttons += m.width + 6.0f;
    const std::string label = hanabi::raw_patch::window_label(w);
    const auto where = [&](Entity& at, int key, float labelW) {
        auto el = div(ctx, mk(at, key),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(labelW), pixels(24.0f)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CAPTION_PT)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_render_layer(layer)
                .with_debug_name(prefix + "_window"));
        hanabi::a11y::describe(el.ent(), {.value = label});
    };
    if (stacked) {
        auto top = div(ctx, mk(outer.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(width), pixels(28.0f)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(layer)
                .with_debug_name(prefix + "_pager_top"));
        where(top.ent(), 1, width);
    }
    auto row = div(ctx, mk(outer.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(width), pixels(30.0f)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(layer)
            .with_debug_name(prefix + "_pager_moves"));
    if (!stacked) where(row.ent(), 1, std::max(80.0f, width - buttons));
    int key = 10;
    const auto press = [&](const char* text, const std::string& dbg,
                           const char* spoken, bool enabled, float bw,
                           std::function<void()> act) {
        auto b = button(ctx, mk(row.ent(), key++),
            ComponentConfig{}
                .with_label(text)
                .with_size(ComponentSize{pixels(bw), pixels(24.0f)})
                .with_margin(Margin{.left = pixels(6.0f)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_border(theme::border_raised(), pixels(1.0f))
                .with_custom_text_color(enabled ? theme::text_primary()
                                                : theme::text_faint())
                .with_font_size(theme::type::CAPTION_PT)
                .with_alignment(TextAlignment::Center)
                .with_corner_radius(6.0f)
                .with_disabled(!enabled)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_render_layer(layer)
                .with_debug_name(dbg));
        hanabi::a11y::describe(b.ent(), {.value = spoken,
                                         .role = hanabi::a11y::Role::Button,
                                         .enabled = enabled});
        if (enabled && act) hanabi::ui::act_on_press(b, std::move(act));
    };
    if (copy)
        press("Copy patch", prefix + "_copy", "Copy the whole raw patch", true,
              86.0f, copy);
    if (!onePage) for (const Move& m : moves)
        press(m.label, prefix + "_" + m.name, m.spoken, m.enabled, m.width,
              [go, to = m.to] { go(to); });
}

}  // namespace ecs::raw_patch_ui
