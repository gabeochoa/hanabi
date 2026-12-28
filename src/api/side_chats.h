#pragma once

// Side chats: a real fork the reader asked to keep out of the thread list.
//
// The server has no verb for any of this, and it doesn't need one. It
// forks the session and carries the question; hiding the child and
// bringing its answer back are choices this client makes about a
// thread that exists in its own right. So a record here is only the
// two ids and when the fork happened. The title comes from the
// catalog row the client sets aside, and the question comes from the
// child's own transcript, which keeps a sensitive fork's words out
// of a file that has no business holding them.
//
// Nothing here sends anything. Adding an answer to the parent quotes
// it into a draft, where the reader can edit it, cut it down, or
// decide it wasn't worth sending after all.

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "types.h"

namespace api::side_chats {

struct Record {
    std::string child;
    std::string parent;
    std::int64_t created_at = 0;
    bool operator==(const Record&) const = default;
};

// One record a child, and never a record that names itself. Asking
// again about a child already held updates where it belongs rather
// than listing it twice under two parents.
inline void remember(std::vector<Record>& records, Record record) {
    if (record.child.empty() || record.parent.empty() ||
        record.child == record.parent)
        return;
    for (Record& held : records)
        if (held.child == record.child) {
            held = std::move(record);
            return;
        }
    records.push_back(std::move(record));
}

inline const Record* find(const std::vector<Record>& records,
                          std::string_view child) {
    for (const Record& record : records)
        if (record.child == child) return &record;
    return nullptr;
}

inline bool holds(const std::vector<Record>& records, std::string_view child) {
    return find(records, child) != nullptr;
}

inline void forget(std::vector<Record>& records, std::string_view child) {
    std::erase_if(records, [&](const Record& r) { return r.child == child; });
}

// A parent's side chats, newest first. Ties keep the order they were
// made in, because two forks in one second shouldn't swap places on
// every read.
inline std::vector<Record> for_parent(const std::vector<Record>& records,
                                      std::string_view parent) {
    std::vector<Record> out;
    for (const Record& record : records)
        if (record.parent == parent) out.push_back(record);
    std::stable_sort(out.begin(), out.end(), [](const Record& a, const Record& b) {
        return a.created_at > b.created_at;
    });
    return out;
}

struct Exchange {
    std::string question;
    std::string answer;
};

inline std::string_view trimmed(std::string_view text) {
    while (!text.empty() &&
           (text.front() == '\n' || text.front() == '\r' || text.front() == ' '))
        text.remove_prefix(1);
    while (!text.empty() &&
           (text.back() == '\n' || text.back() == '\r' || text.back() == ' '))
        text.remove_suffix(1);
    return text;
}

// The newest question this side chat was asked, and the answer that
// followed it.
//
// A fork carries the parent's whole transcript, so "the last thing
// the assistant said" alone would happily quote the parent's own
// history back at it before the side chat had answered anything.
// The answer has to stand after the newest user message, the answer
// is the last assistant text in that stretch (thinking and the
// preamble before a tool call aren't the result), and a question
// still waiting for its reply has no exchange at all.
inline std::optional<Exchange> latest_exchange(
    const std::vector<Message>& messages) {
    std::size_t asked = messages.size();
    for (std::size_t i = messages.size(); i > 0; --i) {
        const Message& m = messages[i - 1];
        if (m.role == Role::User && m.kind == EventKind::Text &&
            !trimmed(m.text).empty()) {
            asked = i - 1;
            break;
        }
    }
    if (asked == messages.size()) return std::nullopt;
    std::string answer;
    for (std::size_t i = asked + 1; i < messages.size(); ++i) {
        const Message& m = messages[i];
        if (m.role == Role::Assistant && m.kind == EventKind::Text &&
            !trimmed(m.text).empty())
            answer = std::string(trimmed(m.text));
    }
    if (answer.empty()) return std::nullopt;
    return Exchange{std::string(trimmed(messages[asked].text)),
                    std::move(answer)};
}

// The exchange as a quote the parent's agent can read without
// guessing where it came from. Every line wears the marker, blanks
// included, so a fenced block or a list in the answer stays inside
// the quote instead of leaking out as the reader's own words.
inline std::string quoted(const Exchange& exchange) {
    const std::string body = "Side chat \xe2\x80\x94 " +
                             std::string(trimmed(exchange.question)) +
                             "\n\n" +
                             std::string(trimmed(exchange.answer));
    std::string out = "> ";
    for (char c : body) {
        out += c;
        if (c == '\n') out += "> ";
    }
    // A blank quoted line reads better without the trailing space.
    std::string clean;
    clean.reserve(out.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (out[i] == ' ' && i + 1 < out.size() && out[i + 1] == '\n' &&
            i > 0 && out[i - 1] == '>')
            continue;
        clean += out[i];
    }
    return clean;
}

// The draft with the answer added after whatever was already typed.
// Adding the same answer twice doesn't quote it twice: a second
// press is far more likely to be a reader who couldn't see the
// first one land than a reader who wants it in there two times.
inline std::string appended(const std::string& draft,
                            const Exchange& exchange) {
    const std::string block = quoted(exchange);
    if (draft.find(block) != std::string::npos) return draft;
    std::string kept = draft;
    while (!kept.empty() && (kept.back() == '\n' || kept.back() == ' '))
        kept.pop_back();
    if (kept.empty()) return block + "\n\n";
    return kept + "\n\n" + block + "\n\n";
}

}  // namespace api::side_chats
