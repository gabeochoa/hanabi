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
// includes already are. This header is only the seam.

#include <cstdint>
#include <string>
#include <vector>

#include "../ui/context_menu.h"
#include "components.h"

namespace ecs::thread_actions {

// The verb behind a row, kept beside the items rather than on them:
// the menu item is what AppKit and the drawn menu share, and what a
// pick means in this app isn't theirs to know.
enum class Action {
    Open, OpenPinned, OpenSplit, Rename, Fork, OpenForkSource, Copy,
    Share, Pin, ExportClipboard, OpenWeb, Archive, Sound, Theme,
    Snooze, ResetOrder, Halt, HaltSubtree, Resume, MoveSpace,
    MoveFolder, Companion, DeleteChat,
    Divider,  // a group hairline; never activates
};

struct Built {
    std::vector<hanabi::surface::MenuItem> items;
    std::vector<Action> actions;  // one a row, in the same order
    std::string targetId;
    std::string orderKey;
};

Built build(AppComponent& app, const api::SessionSummary& target,
            const std::string& orderKey);
// Run a pick against a built list, by action id. False means the id
// isn't there any more, or its row can't act.
bool run_built(AppComponent& app, const Built& built,
               const std::string& pickedAction);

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
