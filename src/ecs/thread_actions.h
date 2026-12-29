#pragma once

// One thread's verbs, for every surface that offers them.
//
// The row menu built this list inside its own render, which was fine
// while the row menu was the only door. The palette is a second door,
// and a second list would drift the first time a verb landed in one
// and not the other -- so the builder and the dispatch moved behind
// this header, and both surfaces read the same items and run a pick
// the same way. A verb added to the row menu reaches the palette in
// that same edit, submenus included, because the items already carry
// their children and their stable action ids.
//
// The implementation stays in sidebar_menu_unit.cpp, where the menu's
// includes already are, and the builder keeps its place in that file
// between the menus it serves. This header is only the seam the
// palette needs: the items, a way to run a pick, and a signature.

#include <cstdint>
#include <string>
#include <vector>

#include "../ui/context_menu.h"
#include "components.h"

namespace ecs::thread_actions {

std::vector<hanabi::surface::MenuItem> items_for(AppComponent& app,
                                                 const std::string& sessionId,
                                                 const std::string& orderKey);
// Rebuild and run, for a surface whose list may be frames old.
bool run(AppComponent& app, const std::string& sessionId,
         const std::string& orderKey, const std::string& actionId);
// One number for everything the builder read, so a cache can ask
// whether the verbs moved without building them a frame.
std::uint64_t signature(AppComponent& app, const std::string& sessionId,
                        const std::string& orderKey);

}  // namespace ecs::thread_actions
