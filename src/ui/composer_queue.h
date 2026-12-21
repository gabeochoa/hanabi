#pragma once

// The queue a person sees: what the server holds, what this Mac is still
// sending, and the one message held while it's being edited.
//
// Server rows come first and in the server's order, because that's the
// order a run will take them. A send in flight hasn't reached the queue
// yet, so it stands below them and "Deliver now" never lands on it --
// the reference puts that action in the last row the server actually
// holds. Blank sends never become rows at all.

#include <cstdint>
#include <string>
#include <vector>

#include "../api/types.h"

namespace hanabi::composer_queue {

enum class Kind { Server, Outgoing, Held };

struct Row {
    Kind kind = Kind::Server;
    std::uint64_t input = 0;   // the server's id, or 0 while it's ours alone
    std::uint64_t local = 0;   // an outgoing send's local handle
    std::string text;
    bool full_text = false;
    api::Apply apply = api::Apply::AfterToolRound;
    std::string author_id;
    std::string author_name;
    std::vector<api::Attachment> files;
};

inline bool blank(const std::string& text, const std::vector<api::Attachment>& files) {
    if (!files.empty()) return false;
    for (char c : text)
        if (c != ' ' && c != '\n' && c != '\t' && c != '\r') return false;
    return true;
}

struct Outgoing {
    std::uint64_t local = 0;
    api::OutgoingMessage message;
    // This send is the held edit on its way back. The held record stays
    // until the server confirms the send, but it and the replacement
    // are one message, so only the replacement gets a row.
    bool closes_edit = false;
};

inline std::vector<Row> rows(const std::vector<api::QueuedInput>& server,
                             const std::vector<Outgoing>& outgoing,
                             const api::HeldQueuedEdit* held) {
    std::vector<Row> out;
    for (const auto& q : server) {
        // The held edit was taken off this queue; a snapshot that hasn't
        // caught up must not draw it twice.
        if (held != nullptr && held->input == q.input) continue;
        if (blank(q.text, q.files)) continue;
        out.push_back({Kind::Server, q.input, 0, q.text, q.full_text, q.apply,
                       q.author_id, q.author_name, q.files});
    }
    bool edit_travelling = false;
    for (const auto& o : outgoing)
        edit_travelling = edit_travelling || o.closes_edit;
    if (held != nullptr && !edit_travelling)
        out.push_back({Kind::Held, held->input, 0, held->original, true, held->apply,
                       "", "", {}});
    for (const auto& o : outgoing) {
        if (blank(o.message.text, o.message.attachments)) continue;
        out.push_back({Kind::Outgoing, 0, o.local, o.message.text, true,
                       o.message.apply, "", "", o.message.attachments});
    }
    return out;
}

// Where "Deliver now" stands: the last server row, or -1 when the server
// holds nothing deliverable.
inline int last_deliverable(const std::vector<Row>& rows) {
    int at = -1;
    for (int i = 0; i < static_cast<int>(rows.size()); ++i)
        if (rows[static_cast<std::size_t>(i)].kind == Kind::Server) at = i;
    return at;
}

inline bool expandable(const Row& row) { return row.text.size() > 60; }

}  // namespace hanabi::composer_queue
