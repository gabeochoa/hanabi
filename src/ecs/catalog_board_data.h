#pragma once

// What the catalog boards read, gathered from the app once per change.
//
// ui/catalog_boards.h is pure and takes its inputs by value; this is the
// one place that assembles them, so the menu's "does Catch Up hold
// anything", the palette's rows, a floating panel and a pane can't each
// gather a slightly different catalog. The derivation is cached on the app
// under a key naming everything it read -- both catalog revisions, the
// Spaces and node-roster revisions, read state, the snoozes still parking
// threads, the questions really parked somewhere, and the switches that
// change membership. A question parking mid-run doesn't move a catalog row,
// which is why the asks carry their own signature, the same reason the
// badge counts give them one.

#include <cstdint>
#include <set>
#include <string>

#include "../settings.h"
#include "../ui/read_cursor.h"
#include "../util/capture_clock.h"
#include "../util/prof.h"
#include "components.h"
#include "snooze_wake.h"

namespace ecs {

// Threads a snooze still parks, under the wake rules the row menu reads:
// due, a message after the snooze, or a settled run after it all wake the
// thread back into the live lists. The store is small, so this runs per
// frame and the board key notices a wake without waiting for a poll.
inline std::set<std::string> parked_snoozes(const AppComponent& app) {
    std::set<std::string> out;
    const std::int64_t now = capture_clock::inbox_now();
    for (const auto& [id, entry] : app.inbox.store.entries()) {
        const api::SessionSummary* sum = app.find_summary(id);
        if (hanabi::snooze_wake::due_at(
                entry.snoozed_until, entry.snoozed_at, now,
                sum != nullptr ? sum->last_run_complete_unix_ms : std::nullopt,
                sum != nullptr ? sum->last_event_unix_ms : std::nullopt))
            out.insert(id);
    }
    return out;
}

inline AppComponent::CatalogBoards& catalog_boards(AppComponent& app) {
    const std::set<std::string> snoozed = parked_snoozes(app);
    std::string asks;
    std::set<std::string> asking;
    for (const auto& [id, pending] : app.attachAsks) {
        if (pending.empty()) continue;
        asking.insert(id);
        asks += id;
        asks += ':';
        for (const auto& ask : pending) asks += ask.id() + ',';
        asks += ';';
    }
    std::string key =
        std::to_string(app.sessionCatalogRevision) + ":" +
        std::to_string(app.subagentCatalogRevision) + ":" +
        std::to_string(app.spacesRevision) + ":" +
        std::to_string(app.nodeRosterRevision) + ":" +
        std::to_string(Settings::get().read_revision()) + ":" +
        std::to_string(Settings::get().get_notify_subagents()) + ":" +
        std::to_string(Settings::get().get_show_hidden_sessions()) + ":" +
        std::to_string(app.showAutomation) + "\x1f" +
        Settings::get().get_hide_sessions_matching() + "\x1f" + asks + "\x1f";
    for (const std::string& id : snoozed) key += id + ',';

    AppComponent::CatalogBoards& boards = app.boards;
    if (boards.key == key) return boards;
    hanabi::prof::Scope _p("boards.derive");
    boards.key = std::move(key);
    hanabi::boards::Options& o = boards.options;
    o = {};
    o.visibility.showHidden = Settings::get().get_show_hidden_sessions();
    o.visibility.hidePattern = Settings::get().get_hide_sessions_matching();
    o.visibility.showAutomation = app.showAutomation;
    o.snoozed = snoozed;
    o.asking = std::move(asking);
    o.subagents_silenced = !Settings::get().get_notify_subagents();
    // The sidebar's unseen mark, exactly: a trailing dot only where the
    // reader has a read cursor and the thread moved past it.
    for (const auto* rows : {&app.sessions, &app.subagentSessions})
        for (const api::SessionSummary& s : *rows)
            if (!s.muted &&
                hanabi::read_cursor::unread_count(
                    s.last_seq, Settings::get().get_read_seq(s.id)) > 0)
                o.unseen.insert(s.id);
    boards.catchQueue =
        hanabi::boards::catch_up_queue(app.sessions, app.subagentSessions, o);
    boards.live =
        hanabi::boards::live_agents(app.sessions, app.subagentSessions, o);
    boards.spaces = hanabi::boards::space_cards(app.spaces, app.sessions, o);
    boards.nodes = hanabi::boards::node_allocation(app.nodeRoster, app.sessions,
                                                    app.subagentSessions);
    return boards;
}

// One conversation's roster, re-walked only when an input moves rather than
// on every streamed frame beside it. The key is the boards key, so a roster
// and the board beside it always read the same catalog.
inline AppComponent::CatalogBoards::RosterState& board_roster(
    AppComponent& app, const std::string& parent) {
    AppComponent::CatalogBoards& boards = catalog_boards(app);
    auto& state = boards.rosters[parent];
    if (state.key != boards.key) {
        state.key = boards.key;
        state.roster = hanabi::boards::subagent_roster(
            parent, app.sessions, app.subagentSessions, boards.options);
    }
    return state;
}

// A board appears only while it holds real data. These are what every
// entrance asks -- the menu, the palette, the sidebar row, the nodes
// popover -- so no entrance can offer a board another one wouldn't.
inline bool catch_up_holds_data(AppComponent& app) {
    return !catalog_boards(app).catchQueue.empty();
}
inline bool live_agents_holds_data(AppComponent& app) {
    return !catalog_boards(app).live.empty();
}
inline bool spaces_hold_data(const AppComponent& app) {
    return !app.spaces.empty();
}
inline bool nodes_hold_data(AppComponent& app) {
    return !catalog_boards(app).nodes.empty();
}

}  // namespace ecs
