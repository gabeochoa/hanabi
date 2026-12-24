// Mounted plugins, in their own unit. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "plugin_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_plugin_system() {
    return std::make_unique<PluginSystem>();
}

}  // namespace ecs
