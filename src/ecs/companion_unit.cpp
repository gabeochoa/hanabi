// The companion pane and its container. The artifact viewer and the
// memory page used to ride along here, which made this the third-slowest
// unit in the build for no reason any of the three shared.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "companion_system.h"
#include "companion_container_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_companion_system() {
    return std::make_unique<CompanionSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_companion_container_system() {
    return std::make_unique<CompanionContainerSystem>();
}


}  // namespace ecs
