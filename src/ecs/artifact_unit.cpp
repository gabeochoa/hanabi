// The artifact viewer and the fetch behind it. The viewer is most of what
// the old companion unit cost, so it doesn't share a unit with a pane and a
// memory page that have nothing to do with rendering a document.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "artifact_viewer_system.h"
#include "artifact_fetch_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_artifact_viewer_system() {
    return std::make_unique<ArtifactViewerSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_artifact_fetch_system() {
    return std::make_unique<ArtifactFetchSystem>();
}

}  // namespace ecs
