#pragma once

// The scripted-UI commands, as far as the runner in main.cpp is concerned.
//
// e2e_commands.h is 6,000 lines of handlers plus the mock fixture they poke,
// and main.cpp included it to register them and ask five questions between
// frames. That put the whole test vocabulary into the app's biggest unit --
// in the scripted build, which is the build a person iterating on the UI
// makes most often. The handlers compile in e2e_unit.cpp now, in the order
// they always registered in, and this is all the runner needs to say about
// them.
//
// Nothing here exists in a shipping build: e2e_unit.cpp is empty without the
// e2e define, and main.cpp only calls these under it.

#include <memory>

#include "../util/latency.h"

namespace afterhours {
class SystemBase;
struct SystemManager;
}  // namespace afterhours

namespace hanabi::e2e_unit {

// Every handler a script can name, in registration order: hanabi's own
// pre-handlers first (a few of them replace a builtin, and a builtin returns
// early once ours has consumed the command), then the library's builtins and
// UI commands, then hanabi's commands, then unknown and cleanup last. A
// windowed run also needs the visible-text registry cleared once a frame,
// because the library only does that itself in test mode, and that system
// goes in ahead of everything so it runs before the frame's render pass.
void register_script_handlers(afterhours::SystemManager& sm, bool windowed);

// The two test-only systems the app registers among its own, rather than
// among the handlers: the capture marker draws with the UI, and the click
// observer has to read the press after the click handling settled it.
std::unique_ptr<afterhours::SystemBase> make_capture_marker_system();
std::unique_ptr<afterhours::SystemBase> make_click_observer_system();

void clear_delayed_latency_inputs();
void stamp_queued_latency_event();
bool latency_outcome_reached(const latency::Watch& watch);

// A `within` deadline that already failed ends the script, and one that's
// still holding keeps the runner from dispatching past it.
bool within_failed();
void clear_within_failed();
bool within_barrier_holds();

}  // namespace hanabi::e2e_unit
