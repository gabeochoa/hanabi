#pragma once

// Putting a text field's caret where its glyphs are, from this side of the
// vendor boundary (afterhours_gaps.md #644).
//
// Neither widget places it there, and they miss in different directions,
// because neither one accounts for the text inset the renderer adds inside
// a label's box. Measured off the draw calls themselves, at 1100x760:
//
//   text_input   the caret and the selection band sit the inset to the
//                LEFT of the glyph edge (-4.80px, -5.20 once a long query
//                has scrolled). The widget offsets its label by the
//                padding less a hard-coded 5, saying that total is the
//                padding, and then places the caret as though the renderer
//                had drawn at the offset rather than the inset inside it.
//
//   text_area    the caret sits BELOW its line (+4.90px at that window,
//                +6.90 at 1728x1117, where it is also +3.00 to the right).
//                The widget builds the caret as an absolute child of the
//                field -- so layout already starts it at the field's
//                content origin, padding included -- and then adds the
//                padding again in the translate, while never adding the
//                inset the line's glyphs got. The two happen to cancel
//                sideways at one window size, which is why this read as a
//                vertical problem in the scripted suite and as a plain
//                misalignment on a real window.
//
// Clicks are out by the inset in both widgets for the same reason, which
// is half a narrow character: clicking the glyph edge before the fifth
// byte of "iiiiiiiiiiii" put the caret on byte 7 in the composer and the
// search field, and byte 6 in the palette.
//
// What it is not is a face. The error doesn't grow with the text -- a
// 1,427px scrolled palette query is out by the same 5px as an empty field
// -- and it doesn't move for accents, CJK, emoji, kerning pairs, a caret
// in the middle of a word, system fonts or text zoom, because the widget
// measures its prefix in the face and at the size the line draws in.
//
// The fix reaches for the field the widget just built, the way
// field_chrome.h already does for the fill and the focused edge. The caret
// and the bands are placed outright rather than nudged, since the widget's
// own numbers also carry its clamp at the field's right edge and, at a ui
// scale other than 1, a second helping of the scale: it hands resolved
// pixels to pixels(), which adaptive layout multiplies again, so a 2x
// capture drew the composer's caret 176px right of its text and twice as
// tall as its line. A click keeps the widget's own listener, multi-click
// and all, with the padding it reads replaced for the length of the call
// by the one number that makes its own arithmetic land on the glyphs.

#include <afterhours/src/plugins/ui/text_input/text_input.h>
#include <afterhours/src/plugins/ui/text_measure.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

#include "../util/small_vector.h"
#include "caret_geometry.h"

namespace hanabi::ui::field_caret {

namespace geometry = hanabi::ui::caret_geometry;
using afterhours::Entity;
using afterhours::ui::Axis;

inline std::string name_of(Entity& e) {
    return e.has<afterhours::ui::UIComponentDebug>()
               ? e.get<afterhours::ui::UIComponentDebug>().name()
               : std::string();
}

inline hanabi::SmallVector<Entity*, 8> children_of(Entity& e) {
    hanabi::SmallVector<Entity*, 8> out;
    if (!e.has<afterhours::ui::UIComponent>()) return out;
    for (const auto child : e.get<afterhours::ui::UIComponent>().children) {
        auto opt = afterhours::ui::UICollectionHolder::getEntityForID(child);
        if (opt.valid()) out.push_back(&opt.asE());
    }
    return out;
}

inline Entity* child_named(Entity& e, const char* name) {
    for (auto* child : children_of(e))
        if (name_of(*child) == name) return child;
    return nullptr;
}

// The inset the renderer will add inside this label's box: the label's own
// override where it has one, the theme's otherwise, at the theme's ui
// scale. The theme snapshot wins over the frame's theme for the reason the
// renderer gives -- a screen may assign a whole preset.
inline float inset_of(Entity* label, const afterhours::ui::Theme& frame) {
    const afterhours::ui::Theme& theme =
        label != nullptr && label->has<afterhours::ui::HasThemeSnapshot>()
            ? label->get<afterhours::ui::HasThemeSnapshot>().theme
            : frame;
    float base = theme.text_inset.x;
    if (label != nullptr && label->has<afterhours::ui::HasLabel>() &&
        label->get<afterhours::ui::HasLabel>().text_inset.has_value())
        base = label->get<afterhours::ui::HasLabel>().text_inset->x;
    return base * theme.ui_scale;
}

inline float scale_of(Entity& e, const afterhours::ui::Theme& theme) {
    return e.get<afterhours::ui::UIComponent>().resolved_scaling_mode ==
                   afterhours::ui::ScalingMode::Adaptive
               ? theme.ui_scale
               : 1.0f;
}

// One absolute child, placed in resolved pixels from its parent's content
// origin. The size goes back through pixels() divided by the scale,
// because adaptive layout is going to multiply it; the position is stated
// as a position rather than a Size, so nothing multiplies it at all.
inline void place(Entity& e, geometry::Box box, float scale) {
    auto& cmp = e.get<afterhours::ui::UIComponent>();
    cmp.absolute_offset_is_size = false;
    cmp.absolute_pos_x = box.x;
    cmp.absolute_pos_y = box.y;
    cmp.desired[Axis::X] = afterhours::ui::pixels(box.w / scale);
    cmp.desired[Axis::Y] = afterhours::ui::pixels(box.h / scale);
}

// The widget's click and drag listeners, kept whole. Both read the field's
// left padding to turn a pointer into a byte offset, and neither adds the
// inset the glyphs got. A multiline field's answer is its padding plus
// the inset, read at click time so a resize can't stale it; a single-line
// field's is stated outright below, because its listener also adds back
// the margin its label offset subtracted and the scroll that offset
// already carries. Wrapped once, on the field entity, since the listeners
// themselves are installed once and live as long as it does.
struct ClickFix : afterhours::BaseComponent {
    std::function<void(Entity&)> click;
    std::function<void(Entity&)> drag;
    float inset = 0.0f;
    // Single-line only: the padding that makes the listener's arithmetic
    // land on the glyphs, refreshed every frame the field is built.
    float inputPad = 0.0f;
    bool area = false;
};

inline void with_inset(Entity& field, const std::function<void(Entity&)>& cb) {
    if (!cb) return;
    auto& cmp = field.get<afterhours::ui::UIComponent>();
    const auto& fix = field.get<ClickFix>();
    const float was = cmp.computed_padd[Axis::left];
    cmp.computed_padd[Axis::left] = fix.area ? was + fix.inset : fix.inputPad;
    cb(field);
    cmp.computed_padd[Axis::left] = was;
}

inline void fix_clicks(Entity& field, float inset, bool area) {
    auto& fix = field.addComponentIfMissing<ClickFix>();
    fix.inset = inset;
    fix.area = area;
    if (field.has<afterhours::ui::HasClickListener>() && !fix.click) {
        fix.click = field.get<afterhours::ui::HasClickListener>().cb;
        field.get<afterhours::ui::HasClickListener>().cb = [](Entity& ent) {
            with_inset(ent, ent.get<ClickFix>().click);
        };
    }
    if (field.has<afterhours::ui::HasDragListener>() && !fix.drag) {
        fix.drag = field.get<afterhours::ui::HasDragListener>().cb;
        field.get<afterhours::ui::HasDragListener>().cb = [](Entity& ent) {
            with_inset(ent, ent.get<ClickFix>().drag);
        };
    }
}

// Where a multiline field's byte 0 glyph starts, measured from the
// field's own rect: its left padding plus the renderer's text inset
// across, and its top padding plus the room the face's line leaves in
// the line div down. The padding is a share of the window, so anything
// painted over an empty field -- the composer's hint, its slash ghost
// -- has to ask for these numbers rather than state constants that
// only agree at one window size. The hint used to ask across and
// centre itself by hand down, which put it about eight pixels above
// the line and made a caret exactly on its glyphs look low. Reads
// last frame's computed padding, the same lag every other number in
// this widget carries on a resize. Zero when the field isn't built.
struct GlyphOrigin {
    float x = 0.0f;
    float y = 0.0f;
};

inline GlyphOrigin area_glyph_origin(Entity& root,
                                     const afterhours::ui::Theme& theme) {
    Entity* field = child_named(root, "text_area_field");
    if (field == nullptr || !field->has<afterhours::ui::UIComponent>())
        return {};
    Entity* line = nullptr;
    for (auto* child : children_of(*field)) {
        const std::string n = name_of(*child);
        if (n == "text_area_line" || n == "text_area_placeholder") {
            line = child;
            break;
        }
    }
    const auto& cmp = field->get<afterhours::ui::UIComponent>();
    GlyphOrigin out;
    out.x = cmp.computed_padd[Axis::left] +
            inset_of(line == nullptr ? field : line, theme);
    if (root.has<afterhours::text_input::HasTextAreaState>()) {
        const auto& state =
            root.get<afterhours::text_input::HasTextAreaState>();
        const float glyphLineH =
            state.render_font_name.empty()
                ? state.area_config.line_height
                : afterhours::ui::measure_text_line(
                      "Ag", state.render_font_name,
                      state.render_font_size, 1.0f)
                      .y;
        out.y = geometry::area_glyphs_y(
            cmp.computed_padd[Axis::top], state.area_config.line_height,
            glyphLineH);
    }
    return out;
}

// A multiline field the widget has just built: the composer, the bug
// report, the memory editor.
inline void align_text_area(Entity& root, const afterhours::ui::Theme& theme) {
    if (!root.has<afterhours::text_input::HasTextAreaState>()) return;
    Entity* field = child_named(root, "text_area_field");
    if (field == nullptr) return;
    auto& state = root.get<afterhours::text_input::HasTextAreaState>();
    const float lineH = state.area_config.line_height;
    if (lineH <= 0.0f) return;

    std::vector<Entity*> lines;
    std::vector<Entity*> bands;
    Entity* caret = nullptr;
    for (auto* child : children_of(*field)) {
        const std::string n = name_of(*child);
        if (n == "text_area_line" || n == "text_area_placeholder")
            lines.push_back(child);
        else if (n == "text_area_selection")
            bands.push_back(child);
        else if (n == "text_area_cursor")
            caret = child;
    }
    const float inset = inset_of(lines.empty() ? field : lines.front(), theme);
    fix_clicks(*field, inset, true);

    // The lines carry the scroll's remainder as a translate, in resolved
    // pixels the widget handed to pixels(). At a ui scale of 1 this writes
    // back what was there.
    for (auto* line : lines) {
        if (!line->has<afterhours::ui::HasUIModifiers>()) continue;
        auto& mods = line->get<afterhours::ui::HasUIModifiers>();
        mods.translate_x = 0.0f;
        mods.translate_y = -std::fmod(state.scroll_offset_y, lineH);
    }
    if ((caret == nullptr && bands.empty()) || state.render_font_name.empty())
        return;

    const std::string text = state.text();
    const auto measure = [&state](std::string_view s) {
        return afterhours::ui::measure_text_line(std::string(s),
                                                 state.render_font_name,
                                                 state.render_font_size, 1.0f)
            .x;
    };
    if (caret != nullptr) {
        const std::size_t row =
            state.layout_cache.line_at_offset(state.cursor_position);
        const std::size_t col =
            state.layout_cache.column_at_offset(state.cursor_position);
        const std::string rowText = state.layout_cache.line_text(text, row);
        const float scale = scale_of(*caret, theme);
        place(*caret,
              geometry::area_caret(
                  inset, measure(std::string_view(rowText).substr(0, col)), row,
                  lineH, state.scroll_offset_y, scale),
              scale);
    }
    if (bands.empty() || !state.has_selection()) return;
    // The same rows the widget drew bands for, in its order, with the rows
    // scrolled out of the field dropped the way it drops them. A frame
    // where the counts disagree is a frame geometry hasn't converged on,
    // and the next one will have it.
    const auto& cmp = field->get<afterhours::ui::UIComponent>();
    const float viewportH = cmp.computed[Axis::Y] - cmp.computed_padd[Axis::Y];
    std::vector<geometry::Box> wanted;
    for (const auto& r : afterhours::text_input::selection_rects(
             state.layout_cache, text, state.selection_start(),
             state.selection_end(), Vector2Type{0.0f, 0.0f}, lineH, measure)) {
        const std::size_t row =
            static_cast<std::size_t>(std::lround(r.y / lineH));
        const float scale = scale_of(*bands.front(), theme);
        geometry::Box box =
            geometry::area_band(inset, r.x, r.x + r.width, row, lineH,
                                state.scroll_offset_y, scale);
        if (viewportH > 0.0f && (box.y + box.h <= 0.0f || box.y >= viewportH))
            continue;
        wanted.push_back(box);
    }
    if (wanted.size() != bands.size()) return;
    std::sort(bands.begin(), bands.end(), [](Entity* a, Entity* b) {
        const auto& ac = a->get<afterhours::ui::UIComponent>();
        const auto& bc = b->get<afterhours::ui::UIComponent>();
        return ac.absolute_pos_y != bc.absolute_pos_y
                   ? ac.absolute_pos_y < bc.absolute_pos_y
                   : ac.absolute_pos_x < bc.absolute_pos_x;
    });
    for (std::size_t i = 0; i < bands.size(); ++i)
        place(*bands[i], wanted[i], scale_of(*bands[i], theme));
}

// A single-line field the widget has just built: every edged field, plus
// the sidebar's two searches, which call the widget directly.
inline void align_text_input(Entity& root, const afterhours::ui::Theme& theme) {
    if (!root.has<afterhours::text_input::HasTextInputState>()) return;
    Entity* field = child_named(root, "text_input_field");
    if (field == nullptr || !field->has<afterhours::ui::HasLabel>()) return;
    auto& state = root.get<afterhours::text_input::HasTextInputState>();
    const float inset = inset_of(field, theme);
    fix_clicks(*field, inset, false);
    const auto state_click_pad = [&] {
        // The listener computes mouse - field - padding + 5 + scroll, and
        // the glyphs start at the label's offset plus the inset, scroll
        // already inside that offset. This is the padding that makes the
        // two the same number.
        field->get<ClickFix>().inputPad =
            field->get<afterhours::ui::HasLabel>().text_x_offset + inset +
            geometry::kWidgetTextMargin + state.scroll_offset_x;
    };
    state_click_pad();
    if (!state.is_focused) return;

    auto* fm = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    if (fm == nullptr) return;
    const auto& cmp = field->get<afterhours::ui::UIComponent>();
    float screenH = 720.0f;
    if (auto* pcr = afterhours::EntityHelper::get_singleton_cmp<
            afterhours::window_manager::ProvidesCurrentResolution>())
        screenH = static_cast<float>(pcr->current_resolution.height);
    const auto& defaults = afterhours::ui::imm::ThemeDefaults::get().theme;
    const float size = afterhours::ui::resolve_font_size(
        cmp.font_size, screenH, cmp.resolved_scaling_mode, defaults.ui_scale,
        defaults.text_scale);
    const afterhours::Font font = fm->get_font(cmp.resolved_font_name());
    const float spacing =
        1.0f + field->get<afterhours::ui::HasLabel>().letter_spacing;
    const auto measure = [&](const std::string& s) {
        return s.empty()
                   ? 0.0f
                   : afterhours::measure_text(font, s.c_str(), size, spacing).x;
    };
    const float glyphLineH =
        afterhours::measure_text(font, "Ag", size, spacing).y;

    // A masked field draws one character a codepoint, so its offsets are
    // codepoint counts into the label rather than bytes into the text.
    std::string display = state.text();
    std::size_t cursor = std::min(state.cursor_position, display.size());
    std::size_t from = state.selection_start();
    std::size_t to = state.selection_end();
    if (state.masked) {
        const std::string plain = display;
        display = field->get<afterhours::ui::HasLabel>().label;
        cursor = afterhours::text_input::codepoint_index_for_byte_offset(
            plain, cursor);
        from = afterhours::text_input::codepoint_index_for_byte_offset(plain,
                                                                       from);
        to = afterhours::text_input::codepoint_index_for_byte_offset(plain, to);
    }
    cursor = std::min(cursor, display.size());
    from = std::min(from, display.size());
    to = std::min(to, display.size());

    // The scroll is decided against the drawn caret, and the label moves
    // with it in the same frame. The widget sets the label's offset before
    // it moves the scroll, so a keystroke that scrolled the field used to
    // show the text a frame behind the caret that scrolled it.
    const float padLeft = cmp.computed_padd[Axis::left];
    const float advance = measure(display.substr(0, cursor));
    auto& label = field->get<afterhours::ui::HasLabel>();
    float glyphsX =
        geometry::input_glyphs_x(label.text_x_offset, inset, padLeft, 0.0f);
    const float delta = geometry::input_scroll_delta(
        glyphsX + advance, glyphsX + measure(display),
        cmp.computed[Axis::X] - padLeft - cmp.computed_padd[Axis::right],
        state.scroll_offset_x);
    state.scroll_offset_x += delta;
    label.text_x_offset -= delta;
    glyphsX -= delta;
    state_click_pad();

    for (auto* child : children_of(*field)) {
        const std::string n = name_of(*child);
        const float scale = scale_of(*child, theme);
        if (n == "cursor")
            place(*child,
                  geometry::input_caret(
                      glyphsX + advance, cmp.computed[Axis::Y], glyphLineH,
                      cmp.computed_padd[Axis::top], size, scale),
                  scale);
        else if (n == "selection")
            place(*child,
                  geometry::input_band(
                      glyphsX, measure(display.substr(0, from)),
                      measure(display.substr(0, to)), cmp.computed[Axis::Y],
                      glyphLineH, cmp.computed_padd[Axis::top], size, scale),
                  scale);
    }
}

}  // namespace hanabi::ui::field_caret
