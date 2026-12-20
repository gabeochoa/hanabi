#pragma once

#include <algorithm>

#include <afterhours/src/core/base_component.h>
#include <afterhours/src/core/entity.h>
#include "theme.h"

namespace hanabi::control {

// The floor is 24 and 28 stays the comfortable figure, so a control already
// at 28 doesn't shrink to meet the floor. Hanabi had one number doing both
// jobs, which meant the audit held every control to 28 and a 24pt design
// button would have failed it.
inline constexpr float kMinHitTarget = theme::control_tokens::kHitFloor;
inline constexpr float kComfortableHitTarget =
    theme::control_tokens::kHitComfortable;
inline constexpr float kClickTargetHeight =
    theme::control_tokens::kClickTargetHeight;

inline constexpr double kPressAlphaScale = theme::opacity::kPressMultiple;

enum class Phase { Normal, Hover, Press, Disabled };

struct State {
    bool hovered = false;
    bool pressed = false;
    bool disabled = false;
    bool selected = false;

    Phase phase() const {
        if (disabled) return Phase::Disabled;
        if (pressed) return Phase::Press;
        if (hovered) return Phase::Hover;
        return Phase::Normal;
    }
};

// The button wash, not the row wash: a dark pane washes text at 14% and a
// press takes that 2.4 times as far. Hanabi washed 9% in both modes and
// pressed at 2.5x, and neither number is in the reference.
inline double wash_opacity(State s) {
    switch (s.phase()) {
        case Phase::Hover: return theme::button_hover_opacity();
        case Phase::Press:
            return theme::button_hover_opacity() * kPressAlphaScale;
        case Phase::Normal:
        case Phase::Disabled: return 0.0;
    }
    return 0.0;
}

inline theme::Color press_bg() {
    return theme::color::to_color(
        theme::declared().text_primary,
        theme::button_hover_opacity() * kPressAlphaScale);
}

inline theme::Color press_over(theme::Color backdrop) {
    return theme::button_press_on(backdrop);
}

inline theme::Color effective_backdrop(theme::Color own,
                                       theme::Color surface) {
    return own.a > 0 ? own : surface;
}

// A catalog row: accent 25% when selected, and then the button wash over it,
// so hover and press still show. An ordinary row is the other rule and lives
// in row_fill() below.
inline theme::Color fill(State s, theme::Color base) {
    if (s.disabled) return theme::disabled_bg();
    const theme::Color ground = s.selected ? theme::selected_on(base) : base;
    const double wash = wash_opacity(s);
    return wash > 0.0 ? theme::over_opacity(theme::declared().text_primary,
                                             ground, wash)
                      : ground;
}

inline theme::Color hover_fill(State s, theme::Color base) {
    if (s.disabled) return theme::disabled_bg();
    State hovered = s;
    hovered.hovered = true;
    return fill(hovered, base);
}

// An ordinary row. Selected draws accent 25% and nothing else, because the
// reference returns a clear wash for a selected row; a press still shows, or
// a row you can't feel yourself pressing reads as dead.
inline theme::Color row_fill(State s, theme::Color base) {
    if (s.disabled) return base;
    if (s.selected)
        return s.pressed ? theme::button_press_on(theme::selected_on(base))
                         : theme::selected_on(base);
    if (s.pressed) return theme::button_press_on(base);
    return s.hovered ? theme::row_hover_on(base) : base;
}

// A catalog plain button has no selected background at all. Its wash is the
// larger of the state wash and a 25% floor, in text colour, or danger for a
// destructive one — so selected and pressed on a dark pane reaches 33.6%.
inline theme::Color plain_button_fill(State s, theme::Color base,
                                      bool destructive_button = false) {
    if (s.disabled) return base;
    return theme::catalog_plain_wash_on(base, wash_opacity(s), s.selected,
                                        destructive_button);
}

// A filled button moves its plate rather than dimming its label.
inline theme::Color filled_fill(State s, theme::Rgb plate, theme::Color ground) {
    switch (s.phase()) {
        case Phase::Disabled: return theme::disabled_fill_on(plate, ground);
        case Phase::Press: return theme::filled_press(plate);
        case Phase::Hover: return theme::filled_hover(plate);
        case Phase::Normal: break;
    }
    return theme::color::to_color(plate);
}

// Unfilled content dims to 70% while pressed and 40% when disabled.
inline theme::Color unfilled_ink(State s, theme::Color ink) {
    if (s.disabled)
        return theme::color::to_color(theme::color::from_color(ink),
                                      theme::opacity::kDisabledUnfilledContent);
    if (s.pressed)
        return theme::color::to_color(theme::color::from_color(ink),
                                      theme::opacity::kPressedUnfilledContent);
    return ink;
}

inline theme::Color ink(State s) {
    if (s.disabled) return theme::disabled_text();
    const theme::Color base = (s.selected || s.hovered || s.pressed)
                                  ? theme::text_primary()
                                  : theme::text_secondary();
    return unfilled_ink(s, base);
}

inline theme::Color ink_emphasized(State s) {
    if (s.disabled) return theme::disabled_text();
    return unfilled_ink(s, theme::text_primary());
}

inline bool meets_hit_target(float w, float h) {
    return std::min(w, h) >= kMinHitTarget;
}

inline afterhours::EntityID& keyboard_pressed_id() {
    static afterhours::EntityID value = -1;
    return value;
}

struct TextSurface : afterhours::BaseComponent {};

inline void mark_text_surface(afterhours::Entity& e) {
    e.addComponentIfMissing<TextSurface>();
}

inline bool is_text_surface(const afterhours::Entity& e) {
    return e.has<TextSurface>();
}

struct Slop {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

inline Slop grow_to_target(float x, float y, float w, float h,
                           float target = kMinHitTarget) {
    const float gw = std::max(w, target);
    const float gh = std::max(h, target);
    return Slop{x - (gw - w) * 0.5f, y - (gh - h) * 0.5f, gw, gh};
}

}  // namespace hanabi::control
