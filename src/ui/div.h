#pragma once

#include <memory>
#include <utility>

#include <afterhours/src/plugins/ui/imm_components.h>

#include "mk.h"
#include "theme.h"

namespace hanabi::ui {

// A component's draw closures, put back under the palette that built
// them. See theme::DrawPalette: without this, every mark a themed pane
// draws for itself takes the chrome colours, because the render pass
// runs after the pane's scope has ended. Chrome components pay nothing,
// and so does a pane wearing the chrome palette -- both are already under
// the palette the render pass will have. The scope marked every pane as a
// pane, so the common thread used to copy a couple of kilobytes of tokens
// and rebuild each closure to restore colours nothing had changed.
inline void restore_pane_palette(afterhours::ui::imm::ComponentConfig& config) {
    if (!theme::in_pane() || !theme::pane_palette_differs()) return;
    if (!config.on_draw_bg && !config.on_draw_fg && !config.on_draw_over) return;
    const auto palette = theme::shared_draw_palette();
    if (config.on_draw_bg) {
        auto draw = std::move(config.on_draw_bg);
        config.on_draw_bg = [palette, draw](RectangleType r) {
            const theme::DrawScope scope(*palette);
            draw(r);
        };
    }
    if (config.on_draw_fg) {
        auto draw = std::move(config.on_draw_fg);
        config.on_draw_fg = [palette, draw](RectangleType r) {
            const theme::DrawScope scope(*palette);
            draw(r);
        };
    }
    if (config.on_draw_over) {
        auto draw = std::move(config.on_draw_over);
        config.on_draw_over = [palette, draw](RectangleType r) {
            const theme::DrawScope scope(*palette);
            draw(r);
        };
    }
}

// A finished fluent chain, moved rather than copied. The builder returns
// ComponentConfig&, so naming one, returning one or choosing one in a
// ternary copy-constructed the whole config -- label, spans and closures --
// even though div itself had learned to move. Inline chains don't need
// this; div and button take the reference and move from it.
inline afterhours::ui::imm::ComponentConfig built_config(
    afterhours::ui::imm::ComponentConfig& config) {
    return std::move(config);
}

inline constexpr struct DivFn {
    template <typename Ctx>
    afterhours::ui::imm::ElementResult operator()(
        Ctx& ctx, afterhours::ui::imm::EntityParent ep,
        afterhours::ui::imm::ComponentConfig& config) const {
        restore_pane_palette(config);
        return afterhours::ui::imm::div(ctx, ep, std::move(config));
    }

    template <typename Ctx>
    afterhours::ui::imm::ElementResult operator()(
        Ctx& ctx, afterhours::ui::imm::EntityParent ep,
        afterhours::ui::imm::ComponentConfig&& config = {}) const {
        restore_pane_palette(config);
        return afterhours::ui::imm::div(ctx, ep, std::move(config));
    }
} div{};

inline constexpr struct ButtonFn {
    template <typename Ctx>
    afterhours::ui::imm::ElementResult operator()(
        Ctx& ctx, afterhours::ui::imm::EntityParent ep,
        afterhours::ui::imm::ComponentConfig& config) const {
        restore_pane_palette(config);
        return afterhours::ui::imm::button(ctx, ep, std::move(config));
    }

    template <typename Ctx>
    afterhours::ui::imm::ElementResult operator()(
        Ctx& ctx, afterhours::ui::imm::EntityParent ep,
        afterhours::ui::imm::ComponentConfig&& config = {}) const {
        restore_pane_palette(config);
        return afterhours::ui::imm::button(ctx, ep, std::move(config));
    }
} button{};

}  // namespace hanabi::ui
