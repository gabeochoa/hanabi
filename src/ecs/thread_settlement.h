#pragma once

// A catalog row, read as the settlement rules need it.
//
// core/thread_settlement.h owns the decision and knows nothing about
// sessions; this is the one translation from a summary to its facts, so
// the carve, the menus and the command can't drift on what counts as
// work in flight. Snoozed arrives as an argument because the inbox
// store owns that membership, the same way the carve already takes it.
//
// Facts::linked stays empty here, deliberately. No backend reports a
// thread's linked change: the catalog row carries no such field on any
// adapter, and the diff reads Hanabi does have answer a number somebody
// named in a message, which isn't a link to the thread it was named in.
// When a backend does report one, it lands in this function and the
// rules already know what to do with it.

#include <algorithm>

#include "../api/types.h"
#include "../core/thread_settlement.h"
#include "thread_model.h"

namespace ecs::model {

inline hanabi::settlement::Activity settlement_activity(
    const api::SessionSummary& s) {
    std::int64_t at = s.updated_at;
    if (s.last_event_unix_ms)
        at = std::max(at, *s.last_event_unix_ms / 1000);
    return {at, s.last_seq};
}

inline hanabi::settlement::Facts settlement_facts(
    const api::SessionSummary& s, bool snoozed) {
    hanabi::settlement::Facts f;
    f.activity = settlement_activity(s);
    f.archived = is_archived(s);
    f.pinned = s.starred;
    f.snoozed = snoozed;
    // Working counts beside Running. It's testimony without a live run
    // behind it, which is weaker evidence, but a rule that filed a
    // thread away while its agent still said it was working would be
    // tidying on a guess.
    f.active_work = is_working_state(s.state);
    f.pending_question = s.asking;
    f.background_work = s.sub_agent_running_count > 0 ||
                        s.working_descendants.value_or(0) > 0;
    f.frozen = s.frozen;
    return f;
}

inline hanabi::settlement::Verdict settlement_of(
    const api::SessionSummary& s, bool snoozed,
    const hanabi::settlement::Inputs& in) {
    return hanabi::settlement::verdict(settlement_facts(s, snoozed), s.id,
                                       in);
}

}  // namespace ecs::model
