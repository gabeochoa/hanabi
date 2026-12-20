// The tab strip and the flow that moves tabs through it.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "tab_bar_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_tab_bar_system() {
    return std::make_unique<TabBarSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_tab_flow_system() {
    return std::make_unique<TabFlowSystem>();
}

}  // namespace ecs
