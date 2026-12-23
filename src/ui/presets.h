#pragma once

#include <string>

#include <afterhours/src/plugins/ui/component_config.h>
#include "control_state.h"
#include "div.h"
#include "theme.h"

// Design-system presets, built from the tokens rather than beside them.
//
// The three design controls come first, because they're the ones a new surface
// should reach for: an action button, an icon button and a chip, all over the
// one pointer state in control_state.h so hover and press can't drift between
// them. Chrome migrated first in the reference and the rest of the app hasn't
// followed yet, so the catalog presets below them are still real and a lane
// shouldn't force every old button into the three.

namespace preset {

using afterhours::Color;
using afterhours::ui::AlignItems;
using afterhours::ui::Axis;
using afterhours::ui::ComponentSize;
using afterhours::ui::FlexDirection;
using afterhours::ui::JustifyContent;
using afterhours::ui::Margin;
using afterhours::ui::Overflow;
using afterhours::ui::Padding;
using afterhours::ui::TextAlignment;
using afterhours::ui::children;
using afterhours::ui::h720;
using afterhours::ui::percent;
using afterhours::ui::pixels;
using afterhours::ui::w1280;
using afterhours::ui::FontSize;
using afterhours::ui::imm::ComponentConfig;

// ============================================================================
// The three design controls
// ============================================================================

enum class ActionKind { Primary, Secondary, Destructive };

// Primary and destructive are filled and move their plate under the pointer.
// Secondary is a ghost: no fill or border at rest, and a wash under it. The
// small size draws 20 high, and its caller owes it a 24pt hit box — a config
// can't add the hit-expand component that would do it here.
inline ComponentConfig ActionButton(const std::string& label, ActionKind kind,
                                    theme::Color ground,
                                    hanabi::control::State state = {},
                                    bool small = false) {
    const theme::control_tokens::Box box =
        small ? theme::control_tokens::kDesignActionSmall
              : theme::control_tokens::kDesignAction;
    const bool filled = kind != ActionKind::Secondary;
    const theme::Rgb plate = kind == ActionKind::Destructive
                                 ? theme::resolved().danger_fill
                                 : theme::resolved().accent_fill;
    hanabi::control::State hovered = state;
    hovered.hovered = true;
    auto config = hanabi::ui::built_config(ComponentConfig{}
        .with_label(label)
        .with_size(ComponentSize{children(), pixels(box.height)})
        .with_padding(Padding{.top = pixels(box.pad_y),
                              .right = pixels(box.pad_x),
                              .bottom = pixels(box.pad_y),
                              .left = pixels(box.pad_x)})
        .with_custom_background(
            filled ? hanabi::control::filled_fill(state, plate, ground)
                   : hanabi::control::plain_button_fill(state, ground))
        .with_custom_hover_bg(
            filled ? hanabi::control::filled_fill(hovered, plate, ground)
                   : hanabi::control::plain_button_fill(hovered, ground))
        .with_custom_text_color(
            state.disabled
                ? (filled ? theme::disabled_filled_label()
                          : theme::disabled_text())
                : (filled ? theme::on_accent()
                          : hanabi::control::ink_emphasized(state)))
        .with_font_size(theme::type::DESIGN_BUTTON)
        .with_font_weight(afterhours::colors::FontWeight::Medium)
        .with_cursor(afterhours::ui::CursorType::Pointer)
        .with_corner_radius(box.radius)
        .with_alignment(TextAlignment::Center));
    config.disabled = state.disabled;
    return config;
}

// A 24x24 wash plate, whatever larger box takes the click. A tooltip and an
// accessibility label are required, not optional, and neither can be set from
// a config alone — the caller owes both.
inline ComponentConfig IconButton(theme::Color ground,
                                  hanabi::control::State state = {},
                                  bool on = false) {
    hanabi::control::State hovered = state;
    hovered.hovered = true;
    const theme::Color rest = on ? theme::design_chip_on_on(ground) : ground;
    auto config = hanabi::ui::built_config(ComponentConfig{}
        .with_size(ComponentSize{pixels(theme::control_tokens::kDesignIconPlate),
                                 pixels(theme::control_tokens::kDesignIconPlate)})
        .with_custom_background(hanabi::control::fill(state, rest))
        .with_custom_hover_bg(hanabi::control::fill(hovered, rest))
        .with_custom_text_color(on ? theme::chip_on_ink()
                                   : hanabi::control::ink(state))
        .with_cursor(afterhours::ui::CursorType::Pointer)
        .with_corner_radius(theme::radius::kDesignButton)
        .with_alignment(TextAlignment::Center));
    config.disabled = state.disabled;
    return config;
}

// A 24-high capsule with a hairline. Off has no fill; on is accent 16% with
// the accent ink corrected for contrast. State has to reach a reader as more
// than colour, so the caller exposes it as a selected trait and "On"/"Off".
inline ComponentConfig Chip(const std::string& label, theme::Color ground, bool on,
                            hanabi::control::State state = {}) {
    const theme::control_tokens::Box box = theme::control_tokens::kDesignChip;
    auto config = hanabi::ui::built_config(ComponentConfig{}
        .with_label(label)
        .with_size(ComponentSize{children(), pixels(box.height)})
        .with_padding(Padding{.top = pixels(box.pad_y),
                              .right = pixels(box.pad_x),
                              .bottom = pixels(box.pad_y),
                              .left = pixels(box.pad_x)})
        .with_custom_background(on ? theme::design_chip_on_on(ground) : ground)
        .with_custom_hover_bg(theme::button_hover_on(
            on ? theme::design_chip_on_on(ground) : ground))
        .with_border(theme::hairline_on(ground), pixels(theme::stroke::kHairline))
        .with_custom_text_color(state.disabled ? theme::disabled_text()
                                : on           ? theme::chip_on_ink()
                                               : theme::text_secondary())
        .with_font_size(theme::type::DESIGN_BUTTON)
        .with_cursor(afterhours::ui::CursorType::Pointer)
        .with_corner_radius(box.height * 0.5f)
        .with_alignment(TextAlignment::Center));
    config.disabled = state.disabled;
    return config;
}

// The catalog primary that everything not yet migrated still draws.
inline ComponentConfig Button(const std::string& label, bool enabled = true) {
    hanabi::control::State state;
    state.disabled = !enabled;
    const theme::control_tokens::Box box = theme::control_tokens::kCatalogPrimary;
    auto config = hanabi::ui::built_config(ComponentConfig{}
        .with_label(label)
        .with_size(ComponentSize{children(), pixels(box.height)})
        .with_padding(Padding{.top = pixels(box.pad_y),
                              .right = pixels(box.pad_x),
                              .bottom = pixels(box.pad_y),
                              .left = pixels(box.pad_x)})
        .with_custom_background(hanabi::control::filled_fill(
            state, theme::resolved().accent_fill, theme::canvas()))
        .with_custom_hover_bg(theme::primary_hover())
        .with_custom_text_color(enabled ? theme::on_accent()
                                        : theme::disabled_filled_label())
        .with_font_size(theme::type::CHROME_BODY)
        .with_font_weight(theme::type::EMPHASIS)
        .with_cursor(afterhours::ui::CursorType::Pointer)
        .with_corner_radius(box.radius)
        .with_alignment(TextAlignment::Center));
    config.disabled = !enabled;
    return config;
}

// ============================================================================
// Section Headers
// ============================================================================

// Section header for sidebar groups ("Staged Changes 3", "Commits 42").
// Default size: percent(1.0f) x h720(24). Fixed height ensures consistent
// font rendering across all section headers.
inline ComponentConfig SectionHeader(const std::string& label) {
    return hanabi::ui::built_config(ComponentConfig{}
        .with_label(label)
        .with_size(ComponentSize{percent(1.0f), h720(22)})
        .with_text_inset(8.0f, afterhours::ui::kTextInset)
        .with_transparent_bg()
        .with_custom_text_color(theme::text_secondary())
        .with_font_size(theme::type::CAPTION)
        .with_alignment(TextAlignment::Left)
        .with_roundness(0.0f));
}

// ============================================================================
// Selectable Rows
// ============================================================================

// Row container for selectable list items (files, commits, branches).
// Sets hover, cursor, flex direction, alignment, gap, and roundness.
// Default size: percent(1.0f) x h720(FILE_ROW_HEIGHT).
inline ComponentConfig SelectableRow(bool selected) {
    auto bg = selected ? theme::selected_bg() : theme::sidebar_bg();
    auto hover = selected ? theme::selected_bg() : theme::row_hover_on(theme::sidebar_bg());
    return hanabi::ui::built_config(ComponentConfig{}
        .with_size(ComponentSize{percent(1.0f),
                                 pixels(static_cast<float>(theme::layout::FILE_ROW_HEIGHT))})
        .with_flex_direction(FlexDirection::Row)
        .with_flex_wrap(afterhours::ui::FlexWrap::NoWrap)
        .with_align_items(AlignItems::Center)
        .with_custom_background(bg)
        .with_custom_hover_bg(hover)
        .with_cursor(afterhours::ui::CursorType::Pointer)
        .with_padding(Padding{
            .top = pixels(0), .right = pixels(4),
            .bottom = pixels(0), .left = pixels(8)})
        .with_gap(pixels(theme::geometry::sidebar::row::kGlyphSpacing))
        .with_corner_radius(theme::radius::kCatalogRow));
}

// ============================================================================
// Badges
// ============================================================================

// Rounded pill badge for branch types, commit decorations, etc.
// Default size: children() x children().
inline ComponentConfig Badge(const std::string& label, Color bg, Color text) {
    return hanabi::ui::built_config(ComponentConfig{}
        .with_label(label)
        .with_size(ComponentSize{children(), children()})
        .with_padding(Padding{
            .top = pixels(theme::control_tokens::kPill.pad_y),
            .right = pixels(theme::control_tokens::kPill.pad_x),
            .bottom = pixels(theme::control_tokens::kPill.pad_y),
            .left = pixels(theme::control_tokens::kPill.pad_x)})
        .with_custom_background(bg)
        .with_custom_text_color(text)
        .with_font_size(theme::type::CAPTION)
        .with_rounded_corners(theme::layout::ROUNDED_CORNERS)
        .with_corner_radius(12.0f)
        .with_alignment(TextAlignment::Center));
}

// ============================================================================
// Text Presets
// ============================================================================

// Body text for primary content (file names, branch names, commit subjects).
// Default size: percent(1.0f) x children(). Left-aligned.
inline ComponentConfig BodyText(const std::string& label) {
    return hanabi::ui::built_config(ComponentConfig{}
        .with_label(label)
        .with_size(ComponentSize{percent(1.0f), children()})
        .with_transparent_bg()
        .with_custom_text_color(theme::text_primary())
        .with_font_size(theme::type::CHROME_BODY)
        .with_alignment(TextAlignment::Left)
        .with_roundness(0.0f));
}

// Secondary/metadata text (hashes, timestamps, tracking info).
// Default size: children() x children().
inline ComponentConfig MetaText(const std::string& label) {
    return hanabi::ui::built_config(ComponentConfig{}
        .with_label(label)
        .with_size(ComponentSize{children(), children()})
        .with_transparent_bg()
        .with_custom_text_color(theme::text_secondary())
        .with_font_size(theme::type::CAPTION)
        .with_roundness(0.0f));
}

// Empty state message ("No changes", "No branches found").
// Default size: percent(1.0f) x children(). Center-aligned.
inline ComponentConfig EmptyStateText(const std::string& label) {
    return hanabi::ui::built_config(ComponentConfig{}
        .with_label(label)
        .with_size(ComponentSize{percent(1.0f), children()})
        .with_custom_text_color(theme::empty_state_text())
        .with_alignment(TextAlignment::Center)
        .with_roundness(0.0f));
}

// Caption text for small labels and indicators.
// Default size: children() x children().
inline ComponentConfig CaptionText(const std::string& label) {
    return hanabi::ui::built_config(ComponentConfig{}
        .with_label(label)
        .with_size(ComponentSize{children(), children()})
        .with_custom_text_color(theme::text_secondary())
        .with_font_size(theme::type::CAPTION)
        .with_roundness(0.0f));
}

// Dialog body message text.
// Default size: percent(1.0f) x children(). Left-aligned.
inline ComponentConfig DialogMessage(const std::string& text) {
    return hanabi::ui::built_config(ComponentConfig{}
        .with_label(text)
        .with_size(ComponentSize{percent(1.0f), children()})
        .with_text_inset(theme::control_tokens::kSheetPadding,
                         theme::control_tokens::kSheetSpacing)
        .with_custom_text_color(theme::text_primary())
        .with_alignment(TextAlignment::Left));
}

// ============================================================================
// Layout / Containers
// ============================================================================

// 1px horizontal separator between rows.
// Default size: percent(1.0f) x pixels(1).
inline ComponentConfig RowSeparator() {
    return hanabi::ui::built_config(ComponentConfig{}
        .with_size(ComponentSize{percent(1.0f), pixels(1)})
        .with_custom_background(theme::row_separator())
        .with_roundness(0.0f));
}

// Scrollable panel (sidebar file list, commit log, refs list).
// Default size: percent(1.0f) x percent(1.0f). Overflow auto on Y axis.
inline ComponentConfig ScrollPanel() {
    return hanabi::ui::built_config(ComponentConfig{}
        .with_size(ComponentSize{percent(1.0f), percent(1.0f)})
        .with_overflow(Overflow::Auto, Axis::Y)
        .with_flex_direction(FlexDirection::Column)
        .with_custom_background(theme::sidebar_bg())
        .with_roundness(0.0f));
}

// Dialog button row (Cancel / OK / Delete).
// Default size: percent(1.0f) x h720(44). Flex-end justified.
inline ComponentConfig DialogButtonRow() {
    return hanabi::ui::built_config(ComponentConfig{}
        .with_size(ComponentSize{percent(1.0f), h720(44)})
        .with_flex_direction(FlexDirection::Row)
        .with_justify_content(JustifyContent::FlexEnd)
        .with_align_items(AlignItems::Center)
        .with_padding(Padding{
            .top = pixels(theme::control_tokens::kSheetSpacing),
            .right = pixels(theme::control_tokens::kSheetPadding),
            .bottom = pixels(theme::control_tokens::kSheetSpacing),
            .left = pixels(theme::control_tokens::kSheetPadding)}));
}

} // namespace preset
