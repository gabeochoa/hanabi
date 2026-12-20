// The scripted-UI commands in a unit of their own. See e2e_unit.h.
//
// Empty in a shipping build, on purpose and visibly: the file is in the app's
// source list either way, so the build graph doesn't have a second shape for
// the scripted twin, and a shipping binary still contains no test vocabulary
// at all. An empty unit costs a few milliseconds.
#include "e2e_unit.h"

#ifdef AFTER_HOURS_ENABLE_E2E_TESTING

#include "system_prelude.h"

#include <afterhours/src/plugins/e2e_testing/e2e_testing.h>
#include <afterhours/src/plugins/e2e_testing/platform_test_input.h>
#include <afterhours/src/plugins/e2e_testing/ui_commands.h>

#include "capture_marker_system.h"
#include "click_observer_system.h"
#include "e2e_commands.h"

namespace hanabi::e2e_unit {

void register_script_handlers(afterhours::SystemManager& sm, bool windowed) {
    namespace t = afterhours::testing;
    if (windowed)
        sm.register_update_system(
            std::make_unique<e2e::NativeModeTextRegistrySystem>());
    e2e::register_hanabi_pre_handlers(sm);
    t::register_builtin_handlers(sm);
    t::ui_commands::register_ui_commands<InputAction>(sm);
    e2e::register_hanabi_commands(sm);
    t::register_unknown_handler(sm);
    t::register_cleanup(sm);
    sm.register_update_system(std::make_unique<e2e::ClickSweepBoundarySystem>());
}

std::unique_ptr<afterhours::SystemBase> make_capture_marker_system() {
    return std::make_unique<ecs::CaptureMarkerSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_click_observer_system() {
    return std::make_unique<ecs::ClickObserverSystem>();
}

void clear_delayed_latency_inputs() { e2e::delayed_latency_inputs().clear(); }
void stamp_queued_latency_event() { e2e::stamp_queued_latency_event(); }
bool latency_outcome_reached(const latency::Watch& watch) {
    return e2e::latency_outcome_reached(watch);
}
bool within_failed() { return e2e::within::within_failed(); }
void clear_within_failed() { e2e::within::within_failed() = false; }
bool within_barrier_holds() { return e2e::within::within_barrier_holds(); }

}  // namespace hanabi::e2e_unit

#endif  // AFTER_HOURS_ENABLE_E2E_TESTING
