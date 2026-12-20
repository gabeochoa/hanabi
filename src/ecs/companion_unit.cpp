// The companion pane and the artifact it shows, with the fetch and the
// memory page beside them.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "companion_system.h"
#include "companion_container_system.h"
#include "artifact_viewer_system.h"
#include "artifact_fetch_system.h"
#include "memory_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_companion_system() {
    return std::make_unique<CompanionSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_companion_container_system() {
    return std::make_unique<CompanionContainerSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_artifact_viewer_system() {
    return std::make_unique<ArtifactViewerSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_artifact_fetch_system() {
    return std::make_unique<ArtifactFetchSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_memory_system() {
    return std::make_unique<MemorySystem>();
}

}  // namespace ecs
