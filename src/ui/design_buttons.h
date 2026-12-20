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
// the token layer can retune every control at once. Filled plates move while ghosts wash, and
// keyboard focus gets the reference's 3pt ring standing outside the plate --
// only while the keyboard is what moved focus, which focus_visible.h decides.

#include <algorithm>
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

inline constexpr float kHitFloor = theme::control_tokens::kHitFloor;
inline constexpr float kComfortableHit = theme::control_tokens::kHitComfortable;
inline constexpr float kClickFeedbackHeight =
    theme::control_tokens::kClickTargetHeight;
inline constexpr float kRadius = theme::radius::kDesignButton;
inline constexpr float kGlyphGap = theme::control_tokens::kDesignActionGlyphGap;
inline constexpr float kFocusRing = theme::stroke::kFocusDesignButtonWidth;
inline constexpr float kFocusRingOffset = theme::stroke::kFocusDesignButtonGap;

enum class Tone { Primary, Secondary, Destructive };
enum class Size { Regular, Small };

struct Metrics {
    float height = 24.0f;      // what is drawn
    float hitHeight = 24.0f;   // what takes the click
    float paddingX = 12.0f;
    float paddingY = 4.0f;
};

[[nodiscard]] inline Metrics metrics_for(theme::control_tokens::Box box) {
    return {box.height, std::max(box.height, kHitFloor), box.pad_x, box.pad_y};
}
[[nodiscard]] inline Metrics action_metrics(Size size) {
    return metrics_for(size == Size::Regular
                           ? theme::control_tokens::kDesignAction
                           : theme::control_tokens::kDesignActionSmall);
}
[[nodiscard]] inline Metrics chip_metrics() {
    return metrics_for(theme::control_tokens::kDesignChip);
}
inline constexpr float kIconPlate = theme::control_tokens::kDesignIconPlate;

[[nodiscard]] inline theme::Color tone_fill(Tone tone) {
    switch (tone) {
        case Tone::Primary: return theme::button_primary();
        case Tone::Secondary: return theme::button_secondary();
        case Tone::Destructive: return theme::danger_fill();
    }
    return theme::button_secondary();
}

namespace detail {
inline ComponentConfig& finish(ComponentConfig& out, control::State state, theme::Color rest,
                               theme::Color hover, theme::Color ink) {
    out.with_custom_background(rest)
        .with_custom_hover_bg(hover)
        .with_custom_text_color(ink)
        .with_font_size(theme::type::DESIGN_BUTTON)
        .with_font_weight(afterhours::colors::FontWeight::Medium)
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
    // Primary and destructive move their plate; secondary is a ghost that
    // washes. A catalog wash over a filled plate is the wrong rule for both.
    const theme::Color ground = theme::panel_bg();
    control::State hovered = state;
    hovered.hovered = true;
    const bool filled = tone != Tone::Secondary;
    const theme::Rgb plate = tone == Tone::Destructive
                                 ? theme::resolved().danger_fill
                                 : theme::resolved().accent_fill;
    const theme::Color rest =
        filled ? control::filled_fill(state, plate, ground)
               : control::plain_button_fill(state, ground);
    detail::finish(out, state, rest,
                   filled ? control::filled_fill(hovered, plate, ground)
                          : control::plain_button_fill(hovered, ground),
                   state.disabled
                       ? (filled ? theme::disabled_filled_label()
                                 : theme::disabled_text())
                       : (filled ? theme::on_accent()
                                 : control::ink_emphasized(state)));
    if (m.height < m.hitHeight) {
        const theme::Color fill = rest;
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
    control::State hovered = state;
    hovered.hovered = true;
    return detail::finish(
        out, state,
        state.disabled ? ground
        : state.pressed ? theme::button_press_on(ground)
        : state.hovered ? theme::button_hover_on(ground) : ground,
        state.disabled ? ground : theme::button_hover_on(ground),
        control::ink(state));
}

inline ComponentConfig chip(float width, int layer, control::State state = {},
                            theme::Color ground = theme::panel_bg()) {
    const Metrics m = chip_metrics();
    theme::Color base = ground;
    if (state.selected) base = theme::design_chip_on_on(ground);
    ComponentConfig out;
    out.with_size(ComponentSize{pixels(width), pixels(m.hitHeight)})
        .with_padding(Padding{.top = pixels(m.paddingY),
                              .left = pixels(m.paddingX),
                              .bottom = pixels(m.paddingY),
                              .right = pixels(m.paddingX)})
        .with_border(theme::hairline_on(ground), pixels(theme::stroke::kHairline))
        .with_render_layer(layer);
    ComponentConfig& done = detail::finish(
        out, state, base,
        state.disabled ? base : theme::button_hover_on(base),
        state.disabled ? theme::disabled_text()
        : state.selected ? theme::chip_on_ink() : control::ink(state));
    done.with_corner_radius(theme::control_tokens::kDesignChip.radius);
    return done;
}

}  // namespace hanabi::design
