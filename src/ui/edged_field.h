#pragma once

// A text_input whose focused edge is a complete rectangle.
//
// text_input sets its own `Border::all(accent, 2px)` when focused, and since
// pin 9ff9079 that border renders with its TOP ROW missing -- measured on
// 18d_palette_empty_dark: 8 accent pixels on y=160 where 506 belong, with the
// bottom row and both verticals intact. Nothing hanabi draws at the field's
// own top edge survives, a foreground stroke included, so it is a clip rather
// than an overpaint. Ruled out by experiment: hanabi's own `.with_border()`,
// the theme ring (`focus_ring_offset`), the field's opaque fill, and a
// post-hoc `HasOnDraw::fg`. afterhours_gaps.md #375 has the measurements.
//
// A WRAPPER owns its own rect, so its border is not inside the field's clip.
// That is why the composer's edge has always been complete: it draws on an
// app-built wrap (`field_chrome::apply_focus_edge`). This puts every other
// field on that same footing -- the wrap carries the chrome the field used to
// carry, and the field fills it transparently.

#include <afterhours/src/plugins/ui/text_input/component.h>
#include "../ecs/text_edit_actions.h"
#include "../ecs/ui_imports.h"
#include "field_caret.h"
#include "field_chrome.h"
#include "secondary_surface.h"
#include "div.h"
#include "theme.h"

namespace hanabi::ui {

// `chrome` is the config the field used to be built with: it carries the
// size, background, border and radius, and is applied to the WRAP. The field
// inside fills it and paints nothing of its own.
template <typename Ctx>
inline afterhours::ui::imm::ElementResult edged_text_input(
    Ctx& ctx, afterhours::ui::imm::EntityParent ep, std::string& value,
    afterhours::ui::imm::ComponentConfig chrome, const std::string& name,
    float fontPx, const std::string& placeholder = {},
    bool focusEdge = true, const std::string& fontName = {}) {
    using namespace afterhours::ui;
    using afterhours::ui::imm::ComponentConfig;

    // `disabled` belongs to the FIELD, not the wrap: it is what stops the
    // widget from accepting keystrokes. Left on the wrap it is decorative, and
    // an overlay that owns the keyboard would let text leak into the field
    // behind it -- which tests/ui/an_overlay_owns_the_typing_too.e2e catches.
    const bool disabled = chrome.is_disabled();
    auto wrap = hanabi::ui::div(ctx, ep,
                                std::move(chrome.with_debug_name(name + "_wrap")));

    auto fieldEp = afterhours::ui::imm::mk(wrap.ent(), 1);
    bool edited = false;
    if (fieldEp.first.get().template has<afterhours::text_input::HasTextInputState>())
        edited = ecs::edit_actions::apply_pending(
            static_cast<int>(fieldEp.first.get().id),
            fieldEp.first.get().template get<afterhours::text_input::HasTextInputState>(), value,
            ecs::edit_actions::app_clipboard());
    ComponentConfig fieldCfg = hanabi::ui::built_config(ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), percent(1.0f)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(pixels(fontPx))
            .with_alignment(TextAlignment::Left)
            .with_disabled(disabled)
            .with_debug_name(name));
    if (!fontName.empty()) fieldCfg.with_font(fontName, pixels(fontPx));
    if (!placeholder.empty()) fieldCfg.with_placeholder(placeholder);
    auto field = afterhours::ui::imm::text_input(ctx, fieldEp, value, std::move(fieldCfg));
    // The caret the widget placed sits the text inset left of the glyphs
    // (afterhours_gaps.md #644); field_caret.h has the measurements.
    hanabi::ui::field_caret::align_text_input(field.ent(), ctx.theme);

    const bool focused =
        field.ent().template has<afterhours::text_input::HasTextInputState>() &&
        field.ent()
            .template get<afterhours::text_input::HasTextInputState>()
            .is_focused;
    // ONE border, in the library's own accent. The wrapper reproduces exactly
    // what text_input would have drawn -- `ctx.theme.accent`, not hanabi's
    // theme::accent(), which is a different blue -- and the field's own copy
    // is cleared, or the two sit adjacent as concentric rings.
    hanabi::ui::field_chrome::clear_focus_border(field.ent().id);
    if (!focusEdge && field.ent().template has<afterhours::ui::UIComponent>())
        for (const auto child :
             field.ent().template get<afterhours::ui::UIComponent>().children)
            hanabi::ui::field_chrome::clear_focus_border(child);
    // A field inside a panel that is itself the box (the palette) wears
    // no edge of its own.
    if (focusEdge)
        hanabi::ui::field_chrome::apply_focus_edge(wrap.ent().id, focused,
                                                   ctx.theme.accent);
    if (edited && !field) return afterhours::ui::imm::ElementResult{true, field.ent()};
    return field;
}

}  // namespace hanabi::ui
