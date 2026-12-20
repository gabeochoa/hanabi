#pragma once

// The three controls chrome is made of: an action button, an icon button and
// a chip.
//
// The measurements are the reference's December ones, and the important part
// is the floor. A regular action is 24 tall, a small one draws 20 and still
// takes clicks over 24, an icon plate is 24 square and a chip is 24 with a
// hairline border. Twenty-eight stays the comfortable figure for controls
// that already have it -- growing every design control to the old floor would
// change the layout these numbers were measured from, which is the opposite
// of what a floor is for.
//
// Colour comes through the theme accessors rather than from numbers here, so
// the token layer can retune every control at once. Hover and press go
// through control::fill, the same mechanism the rest of the app uses, and
// keyboard focus gets the reference's 3pt ring standing outside the plate --
// only while the keyboard is what moved focus, which focus_visible.h decides.

#include <bitset>

#include "../ui_context.h"
#include "control_state.h"
#include "focus_visible.h"
#include "theme.h"

namespace hanabi::design {

using afterhours::ui::AlignItems;
using afterhours::ui::ClickActivationMode;
using afterhours::ui::ComponentSize;
using afterhours::ui::FlexDirection;
using afterhours::ui::FlexWrap;
using afterhours::ui::JustifyContent;
using afterhours::ui::Padding;
using afterhours::ui::TextAlignment;
using afterhours::ui::imm::ComponentConfig;
using afterhours::ui::pixels;

inline constexpr float kHitFloor = 24.0f;
inline constexpr float kComfortableHit = 28.0f;
inline constexpr float kClickFeedbackHeight = 16.0f;
inline constexpr float kRadius = 6.0f;
inline constexpr float kLabelSize = 11.0f;
inline constexpr float kGlyphGap = 4.0f;
inline constexpr float kFocusRing = 3.0f;
inline constexpr float kFocusRingOffset = 2.0f;

enum class Tone { Primary, Secondary, Destructive };
enum class Size { Regular, Small };

struct Metrics {
    float height = 24.0f;      // what is drawn
    float hitHeight = 24.0f;   // what takes the click
    float paddingX = 12.0f;
    float paddingY = 4.0f;
};

[[nodiscard]] inline Metrics action_metrics(Size size) {
    return size == Size::Regular ? Metrics{24.0f, 24.0f, 12.0f, 4.0f}
                                 : Metrics{20.0f, 24.0f, 8.0f, 2.0f};
}
[[nodiscard]] inline Metrics chip_metrics() { return {24.0f, 24.0f, 8.0f, 4.0f}; }
inline constexpr float kIconPlate = 24.0f;

[[nodiscard]] inline theme::Color tone_fill(Tone tone) {
    switch (tone) {
        case Tone::Primary: return theme::button_primary();
        case Tone::Secondary: return theme::button_secondary();
        case Tone::Destructive: return theme::destructive();
    }
    return theme::button_secondary();
}

namespace detail {
inline ComponentConfig& finish(ComponentConfig& out, control::State state, theme::Color base,
                               theme::Color ink) {
    out.with_custom_background(control::fill(state, base))
        .with_custom_hover_bg(control::hover_fill(state, base))
        .with_custom_text_color(state.disabled ? theme::disabled_text() : ink)
        .with_font_size(pixels(kLabelSize))
        .with_alignment(TextAlignment::Center)
        .with_align_items(AlignItems::Center)
        .with_justify_content(JustifyContent::Center)
        .with_click_activation(ClickActivationMode::Press)
        .with_corner_radius(kRadius)
        .with_focus_ring_thickness(ui::focus_visible::armed() ? kFocusRing : 0.0f)
        .with_focus_ring_offset(kFocusRingOffset);
    out.disabled = state.disabled;
    return out;
}
}  // namespace detail

// An action button at a stated width. The small size draws its 20 inside a
// 24 widget, because a control that clicks only where it paints is not the
// reference's control.
inline ComponentConfig action(float width, Tone tone, int layer, control::State state = {},
                              Size size = Size::Regular) {
    const Metrics m = action_metrics(size);
    ComponentConfig out;
    out.with_size(ComponentSize{pixels(width), pixels(m.hitHeight)})
        .with_padding(Padding{.top = pixels(m.paddingY),
                              .left = pixels(m.paddingX),
                              .bottom = pixels(m.paddingY),
                              .right = pixels(m.paddingX)})
        .with_render_layer(layer);
    detail::finish(out, state, tone_fill(tone),
                   tone == Tone::Secondary ? theme::text_primary()
                                           : theme::on_fill(tone_fill(tone)));
    if (m.height < m.hitHeight) {
        const theme::Color fill = control::fill(state, tone_fill(tone));
        const float inset = (m.hitHeight - m.height) * 0.5f;
        const float height = m.height;
        out.with_transparent_bg()
            .with_custom_hover_bg(afterhours::Color{0, 0, 0, 0})
            .with_on_draw_bg([fill, inset, height](RectangleType box) {
                afterhours::draw_rectangle_rounded(
                    RectangleType{box.x, box.y + inset, box.width, height},
                    kRadius / (height * 0.5f), 6, fill, std::bitset<4>().set());
            });
    }
    return out;
}

// The 24 square plate an icon sits on. `ground` is what the plate rests on, so
// hover is a wash over that rather than a block of some other surface.
inline ComponentConfig icon(int layer, control::State state = {},
                            theme::Color ground = theme::panel_bg()) {
    ComponentConfig out;
    out.with_size(ComponentSize{pixels(kIconPlate), pixels(kIconPlate)})
        .with_render_layer(layer);
    return detail::finish(out, state, ground, control::ink(state));
}

inline ComponentConfig chip(float width, int layer, control::State state = {},
                            theme::Color ground = theme::panel_bg()) {
    const Metrics m = chip_metrics();
    theme::Color base = ground;
    if (state.selected) {
        theme::Color tint = theme::accent();
        tint.a = 41;  // the reference's 16% on-fill
        base = theme::over(tint, ground);
    }
    ComponentConfig out;
    out.with_size(ComponentSize{pixels(width), pixels(m.hitHeight)})
        .with_padding(Padding{.top = pixels(m.paddingY),
                              .left = pixels(m.paddingX),
                              .bottom = pixels(m.paddingY),
                              .right = pixels(m.paddingX)})
        .with_border(theme::border(), pixels(1.0f))
        .with_render_layer(layer);
    return detail::finish(out, state, base, control::ink(state));
}

}  // namespace hanabi::design
