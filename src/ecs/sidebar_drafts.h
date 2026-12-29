#pragma once

// Unsent composers, as the sidebar needs to know them.
//
// The draft file also holds queued edits, sent work waiting for a server,
// and other bookkeeping that is nobody's unsent composer. Only reply keys
// become drafts here, and a composer currently rewriting a queued message
// doesn't: its visible words belong to that queued message, while the
// draft it displaced is stashed until the edit ends. Offering to discard
// either one under the word "draft" would be offering to delete work the
// reader didn't name.
//
// This header is the pure half. It decides what an entry is, whether it
// holds work worth showing, and the one line a row or menu may quote.
// Opening, copying and discarding always reload the exact entry first,
// so a snippet capped for the sidebar can never become the copy.

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "../api/draft_key.h"

namespace ecs::model::sidebar_drafts {

struct Entry {
    std::string key;    // the exact persisted key
    std::string id;     // a thread, a new panel, or __kickoff__
    int pane = -1;      // only a pseudo-id belongs to a pane
    std::string snippet;
    bool has_text = false;
    std::size_t attachments = 0;

    [[nodiscard]] bool kickoff() const { return id == "__kickoff__"; }
};

inline bool holds_words(std::string_view text) {
    return text.find_first_not_of(" \t\r\n\v\f") != std::string_view::npos;
}

// Attachments alone are unsent work too. Spaces alone aren't: a section
// count for an accidental space would train the reader to ignore it.
inline bool is_unsent(std::string_view text, std::size_t attachments) {
    return holds_words(text) || attachments > 0;
}

// One line for a row, a menu heading, or a screen reader. Newlines and
// runs of spaces collapse, and the cap backs up over UTF-8 continuation
// bytes so a long draft can't leave half a character in the sidebar.
inline std::string snippet_of(std::string_view text, std::size_t attachments,
                              std::size_t cap = 180) {
    const std::size_t kCap = cap;
    std::string out;
    bool space = false;
    for (const char c : text) {
        const bool blank = c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
                           c == '\v' || c == '\f';
        if (blank) {
            space = !out.empty();
            continue;
        }
        if (space) out.push_back(' ');
        space = false;
        out.push_back(c);
        if (out.size() > kCap) break;
    }
    if (out.size() > kCap) {
        out.resize(kCap);
        while (!out.empty() &&
               (static_cast<unsigned char>(out.back()) & 0xc0) == 0x80)
            out.pop_back();
        if (!out.empty() &&
            static_cast<unsigned char>(out.back()) >= 0xc0)
            out.pop_back();
        out += "\xe2\x80\xa6";
    }
    if (out.empty() && attachments > 0)
        out = attachments == 1 ? "1 file ready to send"
                               : std::to_string(attachments) +
                                     " files ready to send";
    return out;
}

inline std::optional<Entry> entry_of(const std::string& key,
                                     std::string_view text,
                                     std::size_t attachments) {
    const auto reply = api::draft_key::reply_of(key);
    if (!reply || !is_unsent(text, attachments)) return std::nullopt;
    Entry entry;
    entry.key = key;
    entry.id = reply->id;
    entry.pane = reply->pane;
    entry.snippet = snippet_of(text, attachments);
    entry.has_text = holds_words(text);
    entry.attachments = attachments;
    return entry;
}

// The words after a section's own tally. Empty when the section holds no
// draft, because every header carrying "0 drafts" is the same noise as
// none of them carrying it.
inline std::string count_words(int drafts) {
    if (drafts <= 0) return {};
    return " \xc2\xb7 " + std::to_string(drafts) +
           (drafts == 1 ? " draft" : " drafts");
}

}  // namespace ecs::model::sidebar_drafts
