// The transcript, the composer and the digest. By far the biggest
// system, so it is alone: pairing it with anything would only make the
// clean build's critical path longer and that thing's edits slower.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "main_pane_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_main_pane_system() {
    return std::make_unique<MainPaneSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_send_routing_system() {
    return std::make_unique<SendRoutingSystem>();
}

}  // namespace ecs
