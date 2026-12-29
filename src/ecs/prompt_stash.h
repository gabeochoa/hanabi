#pragma once

// One composer, many drafts put away. Cmd+S stashes what's in the box
// -- words and staged files together -- and the shelf above the field
// lists what's waiting, newest first, to restore or delete. The
// stash belongs to the composer it came from, the way the draft
// does: a thread's half-written replies don't surface in another
// thread, and the new-conversation box keeps its own.
//
// Restoring never destroys the draft that's in the box. Whatever is
// there goes into the stash first, so picking the wrong row costs a
// second pick, not the words. The cap refuses rather than evicting
// for the same reason: a hundred drafts in, the reader decides which
// one goes, because the app can't know which one still matters.
//
// The secret guard reads a draft on its way back in, not just on its
// way out. A stash written before the guard existed, or edited on
// disk, can carry a key the live draft never could, so `take` cleans
// the restored words and hands the labels back for the chip that
// holds the send. The list's previews go through the display mask
// too -- a row shouldn't show on screen what the guard is about to
// keep out of the message.
//
// Pure and graphics-free: the composer owns the files and the disk,
// this owns the rules, and a unit test drives them headlessly.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../api/disk_cache.h"
#include "redact_secrets.h"

namespace hanabi::prompt_stash {

inline constexpr std::size_t kMaxDrafts = 100;
// Rows the shelf shows at once. The rest are a page away, because a
// hundred drafts shouldn't be able to eat the transcript.
inline constexpr std::size_t kRowsPerPage = 5;

inline bool has_content(const api::disk_cache::Draft& draft) {
    return !draft.text.empty() || !draft.attachments.empty();
}

inline bool has_content(const api::disk_cache::StashedDraft& draft) {
    return !draft.text.empty() || !draft.attachments.empty();
}

// Put a draft away at the front. False at the cap, with the list
// untouched. The words are cleaned here even though the composer
// already guarded them: this is the door into the file, and a door
// that trusts its caller is how a key gets written down.
inline bool add(std::vector<api::disk_cache::StashedDraft>& stash,
                api::disk_cache::Draft draft, std::int64_t saved_at,
                std::string id) {
    if (!has_content(draft) || stash.size() >= kMaxDrafts) return false;
    api::disk_cache::StashedDraft row;
    row.id = std::move(id);
    row.saved_at = saved_at;
    row.text = redact::quarantine_secrets(draft.text).text;
    row.attachments = std::move(draft.attachments);
    if (!has_content(row)) return false;
    stash.insert(stash.begin(), std::move(row));
    return true;
}

struct Restored {
    api::disk_cache::Draft draft;
    // Secrets kept out of the returning words (and out of the draft
    // that took their place), by label only.
    std::vector<std::string> labels;
};

// Take one row back into the box, stashing whatever the box held.
// The swap is cap-neutral, so a full stash still restores. Nothing
// when the index isn't a row.
inline std::optional<Restored> take(
    std::vector<api::disk_cache::StashedDraft>& stash, std::size_t index,
    api::disk_cache::Draft current, std::int64_t saved_at, std::string id) {
    if (index >= stash.size()) return std::nullopt;
    api::disk_cache::StashedDraft row = std::move(stash[index]);
    stash.erase(stash.begin() + static_cast<std::ptrdiff_t>(index));
    Restored out;
    auto held = redact::quarantine_secrets(row.text);
    out.draft.text = std::move(held.text);
    out.draft.attachments = std::move(row.attachments);
    out.labels = std::move(held.labels);
    if (has_content(current)) {
        auto kept = redact::quarantine_secrets(current.text);
        out.labels.insert(out.labels.end(), kept.labels.begin(),
                          kept.labels.end());
        current.text = std::move(kept.text);
        // Directly, not through add(): a draft that cleaned down to
        // nothing but files still has files, and one that cleaned to
        // nothing at all was only a key, which the chip now reports.
        if (has_content(current)) {
            api::disk_cache::StashedDraft away;
            away.id = std::move(id);
            away.saved_at = saved_at;
            away.text = std::move(current.text);
            away.attachments = std::move(current.attachments);
            stash.insert(stash.begin(), std::move(away));
        }
    }
    return out;
}

// How many pages the shelf needs, and a page number that's real.
// Deleting the last row of the last page is the case this exists
// for: the reader stands on the new last page, not on nothing.
inline std::size_t pages(std::size_t rows) {
    return rows == 0 ? 0 : (rows + kRowsPerPage - 1) / kRowsPerPage;
}
inline std::size_t clamp_page(std::size_t page, std::size_t rows) {
    const std::size_t all = pages(rows);
    return all == 0 || page >= all ? (all == 0 ? 0 : all - 1) : page;
}

// One line for a row: the words flattened and masked for the screen,
// or what the files are when there are no words.
inline std::string preview(const api::disk_cache::StashedDraft& row) {
    const std::string masked = redact::redact_secrets(row.text);
    std::string flat;
    bool space = true;
    for (const char c : masked) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (!space) flat.push_back(' ');
            space = true;
            continue;
        }
        if (static_cast<unsigned char>(c) < 0x20) continue;
        flat.push_back(c);
        space = false;
        if (flat.size() >= 240) break;  // the ellipsis does the rest
    }
    while (!flat.empty() && flat.back() == ' ') flat.pop_back();
    if (!flat.empty()) return flat;
    if (row.attachments.size() == 1) return row.attachments.front().name;
    if (!row.attachments.empty())
        return row.attachments.front().name + " and " +
               std::to_string(row.attachments.size() - 1) + " more";
    return "Empty draft";
}

// The row's second line: how old it is, and what rides with it.
inline std::string age_label(std::int64_t saved_at, std::int64_t now) {
    const std::int64_t seconds = now - saved_at;
    if (saved_at <= 0 || seconds < 60) return "just now";
    if (seconds < 3600) {
        const auto m = seconds / 60;
        return std::to_string(m) + (m == 1 ? " minute ago" : " minutes ago");
    }
    if (seconds < 86400) {
        const auto h = seconds / 3600;
        return std::to_string(h) + (h == 1 ? " hour ago" : " hours ago");
    }
    const auto d = seconds / 86400;
    return std::to_string(d) + (d == 1 ? " day ago" : " days ago");
}

inline std::string meta(const api::disk_cache::StashedDraft& row,
                        std::int64_t now) {
    std::string out = age_label(row.saved_at, now);
    if (!row.attachments.empty()) {
        out += " \xc2\xb7 " + std::to_string(row.attachments.size()) +
               (row.attachments.size() == 1 ? " file \xc2\xb7 " : " files \xc2\xb7 ") +
               row.attachments.front().name;
        if (row.attachments.size() > 1)
            out += ", " + row.attachments[1].name;
        if (row.attachments.size() > 2)
            out += " +" + std::to_string(row.attachments.size() - 2);
    }
    return out;
}

}  // namespace hanabi::prompt_stash
