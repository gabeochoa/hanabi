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
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <string>

#include "../settings.h"
#include "../ui/read_cursor.h"
#include "../util/capture_clock.h"
#include "../util/prof.h"
#include "components.h"
#include "snooze_wake.h"
#include "thread_settlement.h"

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

// The settlement rules as this Mac holds them, against a clock rounded
// to the minute. The rounding is the cache story: the carve compares
// its options every frame, and an unrounded clock would rebuild the
// list every second to learn that no thread had crossed a line measured
// in days. A thread settles within a minute of its time, which is
// closer than anyone can see.
inline const hanabi::settlement::Inputs& settlement_inputs() {
    return Settings::get().settlement_inputs(capture_clock::inbox_now() /
                                             60 * 60);
}

// The reader's three acts, in one place so the row menu, the tab menu
// and the keyboard can't drift on what a record holds. Each reads the
// catalog row rather than a pane's copy, because the watermark has to
// be the activity the carve will compare against.
inline hanabi::settlement::Verdict settlement_of_thread(
    const AppComponent& app, const api::SessionSummary& s) {
    return model::settlement_of(s, parked_snoozes(app).count(s.id) > 0,
                                settlement_inputs());
}
inline void settle_thread(const api::SessionSummary& s) {
    Settings::get().set_settlement_record(
        s.id, hanabi::settlement::settled_by_hand(
                  Settings::get().settlement_record(s.id),
                  model::settlement_activity(s),
                  capture_clock::inbox_now()));
}
inline void unsettle_thread(const api::SessionSummary& s) {
    Settings::get().set_settlement_record(
        s.id, hanabi::settlement::kept_active(
                  Settings::get().settlement_record(s.id),
                  model::settlement_activity(s)));
}
inline void set_thread_auto_opt_out(const std::string& id, bool opt_out) {
    Settings::get().set_settlement_record(
        id, hanabi::settlement::with_auto_opt_out(
                Settings::get().settlement_record(id), opt_out));
}

inline AppComponent::CatalogBoards& catalog_boards(AppComponent& app,
                                                   bool wantNodes = false) {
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
    AppComponent::CatalogBoards::Key key;
    key.sessions = app.sessionCatalogRevision;
    key.children = app.subagentCatalogRevision;
    key.spaces = app.spacesRevision;
    key.nodes = app.nodeRosterRevision;
    key.reads = Settings::get().read_revision();
    key.notifySubagents = Settings::get().get_notify_subagents();
    key.showHidden = Settings::get().get_show_hidden_sessions();
    key.showAutomation = app.showAutomation;
    key.hidePattern = Settings::get().get_hide_sessions_matching();
    key.asks = std::move(asks);
    key.snoozed = snoozed;

    AppComponent::CatalogBoards& boards = app.boards;
    const auto derive_nodes = [&] {
        if (!wantNodes || boards.nodesKey == boards.key) return;
        // Tens of thousands of archived threads still name a node, and
        // the Nodes pane is the only screen that lists them. Every other
        // board derivation -- one a catalog delta -- leaves them on disk.
        boards.nodesKey = boards.key;
        boards.coldNodeRows.clear();
        auto rows =
            hanabi::boards::one_row_an_id(app.sessions, app.subagentSessions);
        // The packed probe says whether a row names a node, so only
        // the rows that do get unpacked. Scanning summaries here
        // allocated a string a text for the whole archive, on every
        // catalog delta the pane stood open through.
        const auto take_cold = [&](const api::ColdCatalog& cold, bool dress) {
            cold.scan_packed([&](std::string_view packed) {
                if (api::catalog_packed::probe(packed).attached_nodes == 0)
                    return;
                boards.coldNodeRows.push_back(
                    api::catalog_packed::unpack(packed));
                if (dress) app.dress_cold(boards.coldNodeRows.back());
                rows.push_back(&boards.coldNodeRows.back());
            });
        };
        take_cold(app.coldSessions, true);
        take_cold(app.coldChildren, false);
        boards.nodes = hanabi::boards::node_allocation(app.nodeRoster, rows);
    };
    if (boards.key == key) {
        derive_nodes();
        return boards;
    }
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
    // reader has a read cursor and the thread moved past it. Only a
    // finished thread can join Catch Up for being unseen, so only a
    // finished thread pays for the read-cursor map.
    for (const auto* rows : {&app.sessions, &app.subagentSessions})
        for (const api::SessionSummary& s : *rows)
            if (s.tag == api::ThreadTag::Done && !s.muted &&
                hanabi::read_cursor::unread_count(
                    s.last_seq, Settings::get().get_read_seq(s.id)) > 0)
                o.unseen.insert(s.id);
    const auto rows =
        hanabi::boards::one_row_an_id(app.sessions, app.subagentSessions);
    boards.catchQueue = hanabi::boards::catch_up_queue(rows, o);
    boards.live = hanabi::boards::live_agents(rows, o);
    boards.spaces = hanabi::boards::space_cards(app.spaces, app.sessions, o);
    boards.nodes.clear();
    boards.coldNodeRows.clear();
    boards.nodesKey.reset();
    derive_nodes();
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
        // The roster walks THROUGH archived children to the live work
        // below them, so it needs the archive's links for this subtree
        // and no more of it. The parent index hands over one parent at
        // a time, and the visited set keeps a cycle in the wire's
        // parent links from turning the collection into a hang.
        std::deque<api::SessionSummary> archived;
        std::vector<const api::SessionSummary*> extra;
        std::unordered_set<std::string> seen{parent};
        std::vector<std::string> queue{parent};
        std::unordered_map<std::string_view,
                           std::vector<const api::SessionSummary*>>
            hotByParent;
        for (const auto* rows : {&app.sessions, &app.subagentSessions})
            for (const auto& child : *rows)
                if (!child.parent_id.empty())
                    hotByParent[child.parent_id].push_back(&child);
        for (std::size_t i = 0; i < queue.size(); ++i) {
            const std::string id = queue[i];
            if (const auto it = hotByParent.find(id);
                it != hotByParent.end())
                for (const auto* child : it->second)
                    if (seen.insert(child->id).second)
                        queue.push_back(child->id);
            for (auto& row : app.coldChildren.children_of(id)) {
                if (!seen.insert(row.id).second) continue;
                queue.push_back(row.id);
                archived.push_back(std::move(row));
                extra.push_back(&archived.back());
            }
        }
        // `archived` dies with the derivation, which is safe exactly
        // because the roster never lists an archived row -- it walks
        // through one and keeps pointers only to what it draws.
        state.roster = hanabi::boards::subagent_roster(
            parent, app.sessions, app.subagentSessions, boards.options,
            extra);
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
    if (!app.nodeRoster.empty()) return true;
    for (const auto* rows : {&app.sessions, &app.subagentSessions})
        for (const auto& s : *rows)
            if (!s.attached_nodes.empty()) return true;
    auto& boards = app.boards;
    if (boards.coldAttachedGeneration != app.coldSessions.generation() ||
        boards.coldChildAttachedGeneration !=
            app.coldChildren.generation()) {
        boards.coldAttachedGeneration = app.coldSessions.generation();
        boards.coldChildAttachedGeneration = app.coldChildren.generation();
        boards.coldAttached = false;
        const auto probe = [&](const api::ColdCatalog& cold) {
            cold.scan_packed([&](std::string_view packed) {
                boards.coldAttached =
                    boards.coldAttached ||
                    api::catalog_packed::probe(packed).attached_nodes > 0;
            });
        };
        probe(app.coldSessions);
        if (!boards.coldAttached) probe(app.coldChildren);
    }
    return boards.coldAttached;
}

}  // namespace ecs
