#pragma once

#include <afterhours/src/plugins/ui.h>
#include <afterhours/src/plugins/window_manager.h>
#include "rl.h"
#include "input_mapping.h"

namespace ui_imm {

using InputAction = ::InputAction;
using UIContextType = afterhours::ui::UIContext<InputAction>;

// Initialize the UI context with screen dimensions and dark theme
inline void initUIContext(int screenWidth, int screenHeight) {
    using namespace afterhours;

    auto* resProv = EntityHelper::get_singleton_cmp<
        window_manager::ProvidesCurrentResolution>();
    if (resProv) {
        resProv->current_resolution = {screenWidth, screenHeight};
    }
}

// Get the root entity for parenting UI elements
inline afterhours::Entity& getUIRootEntity() {
    auto roots = afterhours::EntityQuery({.force_merge = true})
                     .whereHasComponent<afterhours::ui::AutoLayoutRoot>()
                     .gen();
    if (roots.empty()) {
        throw std::runtime_error("No UI root found");
    }
    return roots[0].get();
}

// The library's own systems, registered from ui_context.cpp and only there.
//
// These were inline here, and an inline function that calls a template
// instantiates it in every translation unit that merely includes the header
// -- used or not. So every unit that drew anything paid to instantiate the
// pre-layout, post-layout and render bridges, the batched renderer, the
// toast and modal systems, and everything those reach: time-trace put
// register_render_systems alone at about 120 ms of frontend and the pending
// instantiations it heads at well over a second, in a unit whose whole job
// was one palette. Declarations cost nothing, and the one caller that
// registers them cannot tell the difference.
void registerUIPreLayoutSystems(afterhours::SystemManager& manager);
void registerUIPostLayoutSystems(afterhours::SystemManager& manager);
void registerUIRenderSystems(afterhours::SystemManager& manager);
void registerToastSystems(afterhours::SystemManager& manager);
void registerModalSystems(afterhours::SystemManager& manager);
void registerModalRenderSystems(afterhours::SystemManager& manager);

}  // namespace ui_imm
