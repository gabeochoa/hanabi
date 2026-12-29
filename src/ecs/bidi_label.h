#pragma once

// One line of somebody else's text, drawn the way round that text runs.
//
// ecs/bidi_preview.h has the ordering and the reason the app carries it
// at all. This is the part that puts it on a row: a caller hands over
// the config it would have given `div` or `button`, and a line with no
// right-to-left text in it goes through untouched, byte for byte and
// cost for cost. That's nearly every row in nearly every catalog, so
// the common case can't pay for the interesting one.
//
// A line that does hold Arabic or Hebrew becomes a row of runs inside
// the box the caller already chose. The box doesn't move and neither
// does anything beside it -- a status mark stays at the left of a
// sidebar row, an age keeps its column, a tab's close glyph keeps its
// gutter. The app's chrome isn't translated, so flipping the chrome
// around one Arabic title would move the furniture for a title that
// only asked to read correctly. What changes is inside the field:
// each text takes its direction from its own first strong character,
// a path inside it travels whole, and the ellipsis lands where the
// line actually ends.
//
// Three things the caller still owns, because only the caller knows
// them. A path standing as its own field says so, and runs left to
// right whatever its folders are named in. A title somebody wrapped
// into lines passes the whole title's direction to each line. And a
// search highlight painted from logical offsets isn't drawn under a
// reordered line -- the bands would point at the wrong words, which
// is worse than no bands, so those callers leave the closure off.
//
// The border is the same one bidi_preview.h states. Selectable,
// wrapping text needs order decided per laid-out line with the mapping
// back to logical offsets, and that knowledge is the library's
// (afterhours_gaps.md #673). Nothing here guesses at it.

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>

#include "../ui/accessibility.h"
#include "../ui/title_emoji.h"
#include "bidi_preview.h"
#include "ui_imports.h"

namespace ecs::bidi {

struct Options {
    Direction direction = Direction::Auto;
    // Whether emoji in this text draw as the platform's pictures, the
    // choice hanabi::title_emoji already made for titles. It has to be
    // made here rather than before, because a picture replaces its
    // cluster in the label and the ordering needs the cluster.
    bool pictures = false;
    // The box's width in pixels, when the config says it as a
    // percentage and the caller is the one who knows what that comes
    // to. Only the ellipsis needs it.
    float room = 0.0f;
};

inline Options as_path() { return {Direction::LeftToRight, false}; }
inline Options titled() { return {Direction::Auto, true}; }

namespace label_detail {

// Ellipsize before ordering, in logical order, where the end of the
// line is still the end. The library would have done this inside the
// label; a row of runs has no label left to do it in, so the helper
// takes it over for the lines it reorders. Only a pixel width can be
// priced here -- a percentage doesn't know what it's a percentage of
// yet -- so callers with an ellipsis give the helper pixels, and a
// line that clips keeps clipping inside its box.
inline std::string fitted(std::string text, const ComponentConfig& config,
                          float inset, bool pictures, float known) {
    if (config.text_overflow != TextOverflow::Ellipsis ||
        (known <= 0.0f &&
         config.size.x_axis.dim != afterhours::ui::Dim::Pixels))
        return text;
    const float room =
        (known > 0.0f ? known : config.size.x_axis.value) - 2.0f * inset;
    const float px = config.font_size.dim == afterhours::ui::Dim::Pixels
                         ? config.font_size.value
                         : 0.0f;
    if (room <= 0.0f || px <= 0.0f) return text;
    const auto weight = config.font_weight;
    const bool mono = config.font_name == "mono";
    const auto measure = [px, weight, mono](const char* s) {
        return mono ? theme::text_px_mono(s, px, weight)
                    : theme::text_px(s, px, weight);
    };
    return pictures ? hanabi::emoji::fit(text, room, px, measure)
                    : hanabi::text::fit_to_width(text, room, measure);
}

template <typename Ctx>
inline auto draw(Ctx& ctx, afterhours::ui::imm::EntityParent ep,
                 ComponentConfig& config, Options options,
                 bool control = false) {
    const auto make = [&](ComponentConfig& cfg) {
        // div moves what it's handed, so the config it gets is one
        // this call owns rather than the caller's variable.
        ComponentConfig fresh = std::move(cfg);
        return control ? ecs::button(ctx, ep, fresh) : div(ctx, ep, fresh);
    };
    const std::string original = config.label;
    if (!needs_bidi(original) || config.text_overflow == TextOverflow::Wrap ||
        original.find('\n') != std::string::npos ||
        !config.styled_label.empty() || config.rich_label) {
        if (options.pictures && config.custom_text_color)
            hanabi::title_emoji::apply(config, original,
                                       *config.custom_text_color,
                                       config.font_weight);
        return make(config);
    }

    // The text inset becomes padding. A label's own padding does
    // nothing in this library, so whatever the caller set there wasn't
    // placing the words, and carrying it over would move a reordered
    // line somewhere its neighbours aren't.
    const float inset =
        config.text_inset ? config.text_inset->x : afterhours::ui::kTextInset;
    const std::string text = fitted(original, config, inset, options.pictures, options.room);
    const auto alignment = config.label_alignment;
    const std::string dbg = config.debug_name;
    const auto height = config.size.y_axis;
    const int layer = config.render_layer;
    const int layerOffset = config.render_layer_offset;
    const auto fontName = config.font_name;
    const auto fontSize = config.font_size;
    const bool fontExplicit = config.font_size_explicitly_set;
    const bool fontDefault = config.font_size_is_default;
    const auto weight = config.font_weight;
    const auto letterSpacing = config.letter_spacing;
    const auto lineHeight = config.text_area_line_height;
    const auto textColor = config.custom_text_color;
    const auto textUsage = config.text_color_usage;
    const bool disabled = config.disabled;
    const float xOffset = config.text_x_offset;
    const float yOffset = config.text_y_offset;

    config.label.clear();
    config.styled_label.clear();
    config.text_overflow = TextOverflow::Clip;
    config.with_flex_direction(FlexDirection::Row)
        .with_flex_wrap(FlexWrap::NoWrap)
        .with_align_items(AlignItems::Center)
        .with_justify_content(alignment == TextAlignment::Center ||
                                      (control && alignment == TextAlignment::None)
                                  ? JustifyContent::Center
                              : alignment == TextAlignment::Right
                                  ? JustifyContent::FlexEnd
                                  : JustifyContent::FlexStart)
        .with_padding(Padding{.top = pixels(0),
                              .left = pixels(inset + xOffset),
                              .bottom = pixels(0),
                              .right = pixels(inset)})
        .with_overflow(Overflow::Hidden);
    auto row = make(config);
    // A reader hears the title somebody wrote. The runs are in the
    // order they're drawn, which is not an order worth speaking.
    hanabi::a11y::set_name(row.ent(), original, hanabi::a11y::Role::None);

    const auto& runs = preview_runs(text, options.direction);
    // A line can alternate direction for thousands of characters and
    // the box shows one clipped line of it.
    const std::size_t shown = std::min<std::size_t>(runs.size(), 64);
    for (std::size_t i = 0; i < shown; ++i) {
        ComponentConfig run = hanabi::ui::built_config(ComponentConfig{}
            .with_label(runs[i].text)
            .with_size(ComponentSize{children(), height})
            .with_text_inset(0.0f, 0.0f)
            .with_text_offset(0.0f, yOffset)
            .with_padding(Padding{.top = pixels(0),
                                  .left = pixels(0),
                                  .bottom = pixels(0),
                                  .right = pixels(0)})
            .with_transparent_bg()
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_ignore_pointer_events()
            .with_debug_name(dbg.empty() ? std::string("bidi_run")
                                         : dbg + "_run"));
        run.font_name = fontName;
        run.font_size = fontSize;
        run.font_size_explicitly_set = fontExplicit;
        run.font_size_is_default = fontDefault;
        run.font_weight = weight;
        run.letter_spacing = letterSpacing;
        run.text_area_line_height = lineHeight;
        run.text_color_usage = textUsage;
        run.custom_text_color = textColor;
        run.disabled = disabled;
        if (layer != 0) run.with_render_layer(layer);
        run.render_layer_offset = layerOffset;
        if (options.pictures && textColor)
            hanabi::title_emoji::apply(run, runs[i].text, *textColor, weight);
        div(ctx, mk(row.ent(), 1 + static_cast<int>(i)), run);
    }
    return row;
}

}  // namespace label_detail

template <typename Ctx>
inline auto label(Ctx& ctx, afterhours::ui::imm::EntityParent ep,
                  ComponentConfig& config, Options options = {}) {
    return label_detail::draw(ctx, ep, config, options);
}

template <typename Ctx>
inline auto button(Ctx& ctx, afterhours::ui::imm::EntityParent ep,
                   ComponentConfig& config, Options options = {}) {
    return label_detail::draw(ctx, ep, config, options, true);
}

}  // namespace ecs::bidi
