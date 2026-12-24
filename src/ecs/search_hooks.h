#pragma once

// The shared door between the app and the one message index: driving the
// bounded reads, the facts only the app knows, and opening a hit without
// promising find a match it cannot paint. The sidebar and the search
// panel both come through here, so neither can grow a private corpus.

#include <ctime>
#include <string>
#include <unordered_set>
#include <vector>

#include "../settings.h"
#include "../ui/read_cursor.h"
#include "components.h"
#include "sidebar_buckets.h"

namespace ecs {

inline void drive_search_index(AppComponent& app) {
    hanabi::prof::Scope _p("sidebar.search_index");
    app.sync_message_index_limit();
    std::unordered_set<std::string> open;
    std::vector<const api::Session*> held;
    std::unordered_set<std::string> heldIds;
    for (const auto& pane : app.panes) {
        if (!pane.selectedId.empty()) open.insert(pane.selectedId);
        if (pane.openSession && heldIds.insert(pane.openSession->summary.id).second)
            held.push_back(&*pane.openSession);
    }
    // One copy a thread, pane first. The cache often holds an older copy
    // of an open transcript; handing both to the index made their
    // signatures alternate every frame, so a 3,842-message thread was
    // fully reindexed on every frame beside whatever the reader clicked.
    for (const std::string& id : app.transcriptCache.order())
        if (heldIds.insert(id).second)
            if (const api::Session* s = app.transcriptCache.peek(id)) held.push_back(s);
    app.searchIndex.drive(
        app.sessions, app.subagentSessions, app.sessionCatalogRevision,
        app.subagentCatalogRevision, open, held, &app.coldSessions,
        [&app](const std::string& id) { return app.find_summary(id); },
        &app.coldChildren);
}

// The archive on disk, for a carve. A limit of zero admits every match,
// which is what a search owes its count; an ordinary list asks only for
// the pages the reader opened.
inline model::ColdRows cold_rows(AppComponent& app, std::size_t limit,
                                 std::vector<std::string> pinned = {}) {
    model::ColdRows cold;
    cold.generation = app.coldSessions.generation();
    cold.limit = limit;
    cold.pinned = std::move(pinned);
    cold.scan =
        [&app](const std::function<void(const api::SessionSummary&)>& fn) {
            app.scan_cold(fn);
        };
    cold.childGeneration = app.coldChildren.generation();
    cold.childScan =
        [&app](const std::function<void(const api::SessionSummary&)>& fn) {
            app.coldChildren.scan_rows(fn);
        };
    return cold;
}

inline model::SearchHooks search_hooks(AppComponent& app) {
    model::SearchHooks hooks;
    hooks.revision =
        std::to_string(app.searchIndex.index.version()) + ":" +
        std::to_string(app.spacesRevision) + ":" +
        std::to_string(app.subagentCatalogRevision) + ":" +
        std::to_string(Settings::get().read_revision()) + ":" +
        std::to_string(hanabi::sidebar_query::local_midnight(
            static_cast<std::int64_t>(std::time(nullptr)), 0));
    hooks.content = [&app](const std::string& id,
                           const hanabi::sidebar_query::Query& q) {
        return app.searchIndex.index.matches(id, q);
    };
    hooks.tier = [&app](const std::string& id, const std::string& title,
                        const hanabi::sidebar_query::Query& q) {
        return app.searchIndex.index.tier(id, title, q);
    };
    hooks.enrich = [&app](const api::SessionSummary& s,
                          hanabi::sidebar_query::Query::Facts& f) {
        f.unread = !s.muted &&
                   hanabi::read_cursor::unread_count(
                       s.last_seq, Settings::get().get_read_seq(s.id)) > 0;
        if (s.space_group.rfind("space:", 0) == 0)
            if (const auto* sp = app.find_space(s.space_group.substr(6)))
                f.spaceName = sp->name;
        // A cold Space walk fails open rather than hiding every row a
        // space: query might have meant.
        f.spaceKnown = app.spacesRequested || !app.spaces.empty() ||
                       s.space_group.empty();
        if (const auto* doc = app.searchIndex.index.doc(s.id)) {
            f.hasLink = doc->has_link;
            f.hasDiff = doc->has_diff;
            f.hasIssue = doc->has_issue;
            f.hasCode = doc->has_code;
            f.hasStatus = doc->has_status;
        } else {
            f.hasLink = false;
            f.hasDiff = false;
            f.hasIssue = false;
            f.hasCode = false;
            f.hasStatus = false;
        }
    };
    return hooks;
}

// Open a search hit. Find gets the free text only -- never the operators,
// which are another grammar's words -- and only when the quoted line is
// prose find can paint. A tool or digest-only hit opens at the bottom:
// handing it to find would show "no matches" about a thread search just
// matched, which is the lie the tagged index exists to stop.
inline void open_search_hit(AppComponent& app, const std::string& id,
                            const hanabi::sidebar_query::Query& q) {
    app.requestOpenTab = id;
    // Searching for a thread by name is a commitment, not a glance down a
    // list: the reference accumulates a tab per search hit, while a preview
    // here threw the previous thread (and its draft's tab) away.
    app.requestOpenTabKeep = true;
    app.view = SmartView::Chat;
    const auto snippet = app.searchIndex.index.snippet(id, q);
    if (!q.text.empty() && snippet && snippet->paintable_line()) {
        app.pane().findOpen = true;
        app.pane().findQuery = q.text;
        app.pane().findIndex = 0;
        app.pane().findScrollPending = true;
    }
}

}  // namespace ecs
