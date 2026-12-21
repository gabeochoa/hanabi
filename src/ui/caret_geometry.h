#pragma once

// Where a caret and a selection band belong inside a text field, as plain
// arithmetic with no widget tree attached (src/ui/field_caret.h owns the
// tree, and says why hanabi is placing these at all).
//
// Every coordinate here is in resolved pixels, measured from the field's
// CONTENT origin -- the point an absolutely positioned child of the field
// is laid out from, which is the field's rect plus its padding. That origin
// is the whole story. Padding doesn't appear in the text area's answer at
// all, because the line divs already sit at the content origin and only
// the renderer's text inset stands between them and their glyphs.

#include <algorithm>
#include <cstddef>

namespace hanabi::ui::caret_geometry {

// The margin text_input subtracts from its padding when it sets the label's
// text_x_offset, and adds back in its click listener, in the belief that
// the renderer put it there. The renderer puts the theme text inset there,
// which is 5 only because hanabi's build config says so and only at a ui
// scale of 1.
inline constexpr float kWidgetTextMargin = 5.0f;
// How close to the content edge a text input lets its caret sit before it
// scrolls (the widget's SCROLL_MARGIN).
inline constexpr float kScrollMargin = 4.0f;

struct Box {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

// ---- the multiline field --------------------------------------------------

// A line div sits at the content origin, one line height a row, shifted up
// by the scroll. Its glyphs start the text inset inside it.
inline float area_glyphs_x(float inset, float advance) {
    return inset + advance;
}

// The same glyphs from the field's own rect, rather than its content
// origin, for paint that stands over the field instead of inside it.
// The renderer centres the face's line in the line div, so the top
// padding and half the room that line leaves are the whole offset --
// no share of the font size, and no constant measured at one window.
inline float area_glyphs_y(float padTop, float lineH, float glyphLineH) {
    return padTop + (lineH - glyphLineH) * 0.5f;
}

inline Box area_caret(float inset, float advance, std::size_t row, float lineH,
                      float scrollY, float scale) {
    const float h = std::max(lineH * 0.8f, 12.0f * scale);
    return {area_glyphs_x(inset, advance),
            static_cast<float>(row) * lineH - scrollY + (lineH - h) * 0.5f,
            2.0f * scale, h};
}

inline Box area_band(float inset, float from, float to, std::size_t row,
                     float lineH, float scrollY, float scale) {
    return {area_glyphs_x(inset, from),
            static_cast<float>(row) * lineH - scrollY,
            std::max(to - from, 2.0f * scale), lineH};
}

// ---- the single-line field ------------------------------------------------

// The label is the field itself, offset by whatever the widget wrote into
// text_x_offset this frame, and the renderer adds the inset inside that.
// Reading the offset it actually wrote -- rather than rebuilding it from
// the padding -- is what keeps this from moving the text: the widget's
// offset and the layout's padding are the same number only at a ui scale
// of 1, since the widget hands resolved pixels to pixels() and adaptive
// layout multiplies those again.
inline float input_glyphs_x(float textXOffset, float inset, float padLeft,
                            float advance) {
    return textXOffset + inset - padLeft + advance;
}

// How far the scroll has to move to keep the caret inside the content
// box, decided against where the caret will actually be drawn. The widget
// decides it against a caret the inset to the left, so a long query came
// to rest with its caret past the content edge. The caller applies the
// same distance to the label's offset in the opposite direction, which
// moves the glyphs and the caret together in the frame the keystroke
// landed rather than leaving the text a frame behind. A field whose
// content box hasn't been laid out yet doesn't scroll.
inline float input_scroll_delta(float caret, float right, float contentW,
                                float scrollX) {
    if (contentW <= 0.0f) return 0.0f;
    // Text that no longer fills the field comes back to the start first.
    // The widget only scrolls far enough to put the caret on its margin,
    // so replacing a long query with a short one left the short one
    // shifted left, half outside the field, until something else scrolled.
    float delta = 0.0f;
    if (right < contentW - kScrollMargin)
        delta = std::max(right - (contentW - kScrollMargin), -scrollX);
    caret -= delta;
    if (caret > contentW - kScrollMargin)
        delta += caret - (contentW - kScrollMargin);
    else if (caret < kScrollMargin)
        delta += caret - kScrollMargin;
    return std::max(delta, -scrollX);
}

// The caret starts where the glyphs start. The renderer centres the glyph
// block in the field, so the top is half the room the block leaves, less
// the padding the content origin already carries.
inline float input_top(float fieldH, float glyphLineH, float padTop) {
    return (fieldH - glyphLineH) * 0.5f - padTop;
}

inline Box input_caret(float glyphsX, float fieldH, float glyphLineH,
                       float padTop, float fontSize, float scale) {
    return {glyphsX, input_top(fieldH, glyphLineH, padTop), 2.0f * scale,
            fontSize};
}

inline Box input_band(float glyphsX, float from, float to, float fieldH,
                      float glyphLineH, float padTop, float fontSize,
                      float scale) {
    return {glyphsX + from, input_top(fieldH, glyphLineH, padTop),
            std::max(to - from, 2.0f * scale), fontSize};
}

}  // namespace hanabi::ui::caret_geometry
