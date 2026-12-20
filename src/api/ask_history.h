#pragma once

// What a settled question says in the transcript.
//
// The dock owns answering, and while it does the row is one waiting line.
// Afterwards the row is the only record that the agent asked, so its head
// names how the ask ended and one honest line says what that meant. Pure:
// the renderer adds the clock, because only it knows the reader's zone.

#include <string>
#include <string_view>

#include "types.h"

namespace api::ask_history {

inline bool approval(const AskFacts& a) { return a.kind == "approval"; }

inline bool timed_out(const AskFacts& a) {
    return a.by.find("timeout") != std::string::npos ||
           a.by.find("timed") != std::string::npos;
}

inline std::string head(const AskFacts& a) {
    if (a.action.empty())
        return approval(a) ? "Waiting for approval" : "Waiting for an answer";
    if (timed_out(a)) return "Timed out";
    if (a.action == "accept") return approval(a) ? "Approved" : "Answered";
    if (a.action == "decline") return approval(a) ? "Denied" : "Refused";
    if (a.action == "cancel")
        return a.by.empty() || a.by == "user" ? "Dismissed" : "Settled";
    return "Settled";
}

inline std::string detail(const AskFacts& a) {
    if (!a.child_session.empty())
        return "This was asked in a sub-agent's conversation.";
    if (a.action.empty()) return "";
    if (timed_out(a))
        return "No answer arrived in time, so the agent went ahead on its "
               "own assumptions";
    if (a.action == "decline" && approval(a))
        return "This was denied, and the tool call was refused.";
    if (a.action == "accept") return a.answer;
    return "";
}

}  // namespace api::ask_history
