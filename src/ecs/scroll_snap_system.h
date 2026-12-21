#pragma once

// A trackpad sits under the fingers.
//
// Afterhours eases every scroll view toward its target and only then
// adds this frame's wheel delta, so a precise tick used to paint
// nothing at all on the frame it arrived and 28% of itself on the next
// one. macOS momentum is already smooth; easing it again is a second
// smoothing the reader feels as lag, and the latency trace said so in
// frames -- zero changed pixels on the tick's frame, the jump button
// three frames later.
//
// This runs after the library's scroll input and before render. When
// the delta was precise, each rendered view under the pointer takes
// its target whole,
// so the tick is on screen in the frame that received it. The
// transcript builds half a viewport of overscan each side, which is
// what makes that safe for any tick a hand produces. A notched wheel
// keeps its glide, because a detent really is a step and the script
// that gates the glide still has something to gate.

#include <afterhours/src/plugins/input_system.h>
#include <afterhours/src/plugins/ui/components.h>
#include "ui_imports.h"

namespace ecs {

struct ScrollSnapSystem : afterhours::System<> {
    void once(float) override {
        if (afterhours::input::get_mouse_wheel_kind() !=
            afterhours::WheelDeltaKind::Precise)
            return;
        const auto wheel = afterhours::input::get_mouse_wheel_move_v();
        if (wheel.x == 0.0f && wheel.y == 0.0f) return;
        const auto* ctx =
            afterhours::EntityHelper::get_singleton_cmp<UIContext<InputAction>>();
        if (ctx == nullptr || ctx->pointer_is_owned_externally()) return;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::HasScrollView>() ||
                !e->has<afterhours::ui::UIComponent>())
                continue;
            const auto& cmp = e->get<afterhours::ui::UIComponent>();
            const auto rect = cmp.rect();
            const auto pos = ctx->mouse.pos;
            // The tick only settles the views it could have moved. A
            // precise delta over the transcript must not cancel a glide
            // still finishing in the sidebar.
            if (!cmp.was_rendered_to_screen || cmp.should_hide ||
                !ctx->is_input_allowed(e->id) || pos.x < rect.x ||
                pos.y < rect.y || pos.x >= rect.x + rect.width ||
                pos.y >= rect.y + rect.height)
                continue;
            auto& sv = e->get<afterhours::ui::HasScrollView>();
            sv.scroll_offset = sv.scroll_target;
            sv.last_eased_offset = sv.scroll_offset;
        }
    }
};

}  // namespace ecs
