// Loading, and the layout it feeds.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "loader_system.h"
#include "layout_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_loader_system() {
    return std::make_unique<LoaderSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_layout_system() {
    return std::make_unique<LayoutSystem>();
}

LoaderPersistStats loader_persist_stats() {
    const auto& cost = LoaderSystem::persist_cost();
    return {LoaderSystem::persist_requests().load(), cost.calls, cost.totalMs,
            cost.maxMs};
}

}  // namespace ecs
