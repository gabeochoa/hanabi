#pragma once

// What a thread wears, asked in one place.
//
// Three surfaces need the same answer -- the pane scope, the tab strip
// and the little marker in the pane header -- and a thread whose pane is
// Dracula under a tab striped for the app theme would be telling two
// stories about one conversation. So the layering in ui/machine_theme.h
// gets its inputs here, from the catalog and from whichever pane holds
// the thread open.
//
// Both copies matter. The list row carries the machines a thread is
// attached to, which is what lets a closed tab wear its machine's
// stripe, but attaching a machine from the composer lands on the open
// session and only reaches the catalog on a later refresh. Reading one
// copy alone would either miss the attach the reader just made or miss
// every thread they haven't opened.

#include "components.h"
#include "../ui/machine_theme.h"

#include <optional>
#include <string>
#include <vector>

namespace ecs::thread_look {

inline std::vector<std::string> machines_for(const AppComponent& app,
                                             const std::string& id) {
    std::vector<std::string> out;
    if (id.empty()) return out;
    const auto add = [&](const std::string& m) {
        if (m.empty()) return;
        for (const std::string& have : out)
            if (have == m) return;
        out.push_back(m);
    };
    if (const auto* row = app.find_summary(id))
        for (const std::string& m : row->attached_nodes) add(m);
    for (const Pane& pane : app.panes) {
        if (!pane.openSession || pane.openSession->summary.id != id) continue;
        for (const std::string& m : pane.openSession->summary.attached_nodes)
            add(m);
        for (const std::string& m : pane.openSession->attached_nodes) add(m);
    }
    return out;
}

inline std::optional<hanabi::machine_theme::Assignment> machine_for(
    const AppComponent& app, const std::string& id) {
    return hanabi::machine_theme::assignment_for(
        machines_for(app, id), Settings::get().get_machine_themes());
}

inline hanabi::session_theme::Choice choice_for(const AppComponent& app,
                                                const std::string& id) {
    return hanabi::machine_theme::effective(
        hanabi::session_theme::parse(Settings::get().get_session_theme(id)),
        machine_for(app, id));
}

}  // namespace ecs::thread_look
