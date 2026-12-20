// The one unit that instantiates the library's UI systems. See ui_context.h
// for why these definitions don't live in the header.
#include "ui_context.h"

#include <afterhours/src/plugins/modal.h>
#include <afterhours/src/plugins/toast.h>

namespace ui_imm {

void registerUIPreLayoutSystems(afterhours::SystemManager& manager) {
    afterhours::ui::register_before_ui_updates<InputAction>(manager);
}

void registerUIPostLayoutSystems(afterhours::SystemManager& manager) {
    afterhours::ui::register_after_ui_updates<InputAction>(manager);
}

void registerUIRenderSystems(afterhours::SystemManager& manager) {
    afterhours::ui::register_render_systems<InputAction>(manager);
}

void registerToastSystems(afterhours::SystemManager& manager) {
    afterhours::toast::enforce_singletons(manager);
    afterhours::toast::register_update_systems(manager);
    afterhours::toast::register_layout_systems<InputAction>(manager);
}

void registerModalSystems(afterhours::SystemManager& manager) {
    afterhours::modal::enforce_singletons(manager);
    afterhours::modal::register_update_systems<InputAction>(manager);
}

void registerModalRenderSystems(afterhours::SystemManager& manager) {
    afterhours::modal::register_render_systems<InputAction>(manager);
}

}  // namespace ui_imm
