// The sidebar alone, for the same reason at a smaller scale.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "sidebar_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_sidebar_system() {
    return std::make_unique<SidebarSystem>();
}

void render_backdrop_gpu_pass() { shell::render_gpu_fields(); }

}  // namespace ecs
