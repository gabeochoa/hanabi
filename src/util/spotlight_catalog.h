#pragma once

// What this app puts in the system-wide Spotlight index, and when it tries
// again after Spotlight says no.
//
// Titles only, with a date as the description. A preview is conversation
// content, and this index is readable by anything that can search the
// account -- a screen share, another app, someone at the keyboard -- so
// there is no field here a preview could travel in. Children are out
// because a child's title restates its parent's, a session that asked not
// to be listed is out, and so is anything storage refuses or the
// known-sensitive latch remembers, since a poll may answer without the set
// an attach already reported.
//
// The native sync reconciles the whole catalog against its manifest, so the
// first sync on this build also retracts what an older one indexed: a
// filtered session is simply missing from the current identifiers, and a
// kept one is rewritten without its preview.

#include <algorithm>
#include <branding.h>
#include <cctype>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include "../api/types.h"

namespace hanabi::spotlight {

inline constexpr std::size_t kMaxCatalogItems = 2000;
inline constexpr std::size_t kMaxTitleBytes = 240;

struct Item {
    std::string id;
    std::string title;
    std::string url;
    int64_t updated_at = 0;  // unix seconds; the description is this date
};

inline std::string utf8_prefix(std::string value, std::size_t limit) {
    if (value.size() <= limit) return value;
    std::size_t cut = limit;
    while (cut > 0 && (static_cast<unsigned char>(value[cut]) & 0xc0u) == 0x80u)
        --cut;
    value.resize(cut);
    return value;
}

inline std::string path_segment(const std::string& value) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size());
    for (unsigned char c : value) {
        const bool safe =
            std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~';
        if (safe) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0f]);
        }
    }
    return out;
}

// When the session last moved, as the row best knows it. The catalog row's
// own event clock first, because `updated_at` is another backend's field and
// the chat socket never fills it.
inline int64_t moved_at(const api::SessionSummary& s) {
    if (s.last_event_unix_ms && *s.last_event_unix_ms > 0)
        return *s.last_event_unix_ms / 1000;
    return s.updated_at;
}

inline bool indexable(const api::SessionSummary& s,
                      const std::unordered_set<std::string>& known_sensitive) {
    return !s.id.empty() && s.parent_id.empty() && !s.hidden &&
           !api::session_modes_refuse_storage(s) &&
           known_sensitive.count(s.id) == 0;
}

inline std::vector<Item> make_catalog(
    const std::vector<api::SessionSummary>& sessions,
    const std::unordered_set<std::string>& known_sensitive = {},
    const std::function<void(
        const std::function<void(const api::SessionSummary&)>&)>& coldScan =
        {}) {
    std::vector<const api::SessionSummary*> ordered;
    ordered.reserve(sessions.size());
    for (const auto& session : sessions)
        if (indexable(session, known_sensitive)) ordered.push_back(&session);
    // Only the newest few thousand are indexed, so the archive only
    // ever offers that many candidates, trimmed as the scan goes.
    std::deque<api::SessionSummary> cold;
    if (coldScan) {
        std::vector<api::SessionSummary> kept;
        coldScan([&](const api::SessionSummary& session) {
            if (!indexable(session, known_sensitive)) return;
            kept.push_back(session);
            if (kept.size() > kMaxCatalogItems + 1024) {
                std::nth_element(
                    kept.begin(),
                    kept.begin() + static_cast<long>(kMaxCatalogItems),
                    kept.end(), [](const auto& a, const auto& b) {
                        return moved_at(a) > moved_at(b);
                    });
                kept.resize(kMaxCatalogItems);
            }
        });
        for (auto& row : kept) {
            cold.push_back(std::move(row));
            ordered.push_back(&cold.back());
        }
    }
    // Only the newest few thousand are indexed, so only they get sorted.
    // A live feed changes the catalog about once a second, and stable-
    // sorting every row each time to keep 2,000 was frame work sized by
    // the archive. The index in the pair keeps ties in catalog order,
    // which is what the stable sort promised.
    std::vector<std::size_t> at(ordered.size());
    for (std::size_t i = 0; i < at.size(); ++i) at[i] = i;
    const auto newer = [&](std::size_t a, std::size_t b) {
        const int64_t ma = moved_at(*ordered[a]), mb = moved_at(*ordered[b]);
        return ma != mb ? ma > mb : a < b;
    };
    const std::size_t keep = std::min(at.size(), kMaxCatalogItems);
    if (keep < at.size())
        std::nth_element(at.begin(), at.begin() + static_cast<long>(keep), at.end(), newer);
    std::sort(at.begin(), at.begin() + static_cast<long>(keep), newer);
    std::vector<const api::SessionSummary*> newest;
    newest.reserve(keep);
    for (std::size_t i = 0; i < keep; ++i) newest.push_back(ordered[at[i]]);
    ordered = std::move(newest);

    std::vector<Item> result;
    result.reserve(std::min(ordered.size(), kMaxCatalogItems));
    std::unordered_set<std::string> seen;
    seen.reserve(result.capacity());
    for (const auto* session : ordered) {
        if (result.size() == kMaxCatalogItems) break;
        if (!seen.insert(session->id).second) continue;
        Item item;
        item.id = session->id;
        item.title = utf8_prefix(
            session->title.empty() ? "Untitled thread" : session->title,
            kMaxTitleBytes);
        item.url = std::string(product_branding::kUrlScheme) + "://thread/" +
                   path_segment(session->id);
        item.updated_at = moved_at(*session);
        result.push_back(std::move(item));
    }
    return result;
}

// What Spotlight shows that is worth re-indexing for. The date is left out on
// purpose, as the reference leaves it out: a thread whose clock moved has
// not changed its title, and re-pushing the catalog for that would defeat
// the signature. Membership is in it, which is what makes a session that
// turns sensitive a retraction rather than a shrug.
inline std::size_t signature(const std::vector<Item>& items) {
    std::size_t value = items.size() * 1000003u;
    for (const auto& item : items) {
        value = value * 1000003u + std::hash<std::string>{}(item.id);
        value = value * 1000003u + std::hash<std::string>{}(item.title);
        value = value * 1000003u + std::hash<std::string>{}(item.url);
    }
    return value;
}

// How a refused sync is tried again.
//
// The old code marked a catalog indexed the moment it was handed over, so a
// refusal -- including a refused retraction -- was never retried until the
// catalog happened to change. A retraction that was refused leaves the
// result in the index, which means it stays owed. This gate waits for the
// answer, backs off, and gives up only on Spotlight's own "never" or after
// eight attempts, until the catalog changes and asks a new question.
enum class SyncOutcome { Idle, NonBundled, Indexing, Ready, Error, PersistentError };

inline constexpr int64_t kRetryBaseSeconds = 20;
inline constexpr int64_t kRetryCapSeconds = 300;
inline constexpr int kRetryMaxAttempts = 8;

inline int64_t retry_delay(int failures) {
    if (failures <= 0) return 0;
    int64_t delay = kRetryBaseSeconds;
    for (int i = 1; i < failures && delay < kRetryCapSeconds; ++i) delay *= 2;
    return std::min(delay, kRetryCapSeconds);
}

struct SyncGate {
    // True when the caller should hand this catalog to Spotlight now.
    bool should_sync(std::size_t wanted, int64_t now, SyncOutcome outcome) {
        if (!have_wanted_ || wanted != wanted_) {
            wanted_ = wanted;
            have_wanted_ = true;
            failures_ = 0;
            not_before_ = 0;
            stopped_ = false;
        }
        if (awaiting_) {
            switch (outcome) {
                case SyncOutcome::Indexing:
                case SyncOutcome::Idle:
                    return false;  // one manifest, one writer at a time
                case SyncOutcome::Ready:
                case SyncOutcome::NonBundled:
                    awaiting_ = false;
                    synced_ = sent_;
                    have_synced_ = true;
                    failures_ = 0;
                    break;
                case SyncOutcome::Error:
                case SyncOutcome::PersistentError:
                    awaiting_ = false;
                    // A catalog that moved on is a new question, and the
                    // refusal answered the old one.
                    if (sent_ != wanted_) break;
                    ++failures_;
                    if (outcome == SyncOutcome::PersistentError ||
                        failures_ >= kRetryMaxAttempts)
                        stopped_ = true;
                    else
                        not_before_ = now + retry_delay(failures_);
                    break;
            }
        }
        if (have_synced_ && synced_ == wanted_) return false;
        if (stopped_ || now < not_before_) return false;
        sent_ = wanted_;
        awaiting_ = true;
        return true;
    }

    // Forget what was synced. Turning indexing back on has to send the
    // catalog again even when nothing in it moved, because the clear took
    // it out of an index this gate still believes is current.
    void reset() { *this = SyncGate{}; }

   private:
    std::size_t wanted_ = 0;
    std::size_t sent_ = 0;
    std::size_t synced_ = 0;
    bool have_wanted_ = false;
    bool have_synced_ = false;
    bool awaiting_ = false;
    bool stopped_ = false;
    int failures_ = 0;
    int64_t not_before_ = 0;
};

// The switch around the gate.
//
// Off is a retraction rather than a pause. Stopping the sync alone would
// leave every title already indexed readable from anywhere on the account,
// which is the opposite of what somebody turning this off asked for, so the
// first frame that sees it off -- including the first frame of a launch
// whose file says off -- owes a clear, and a refused clear stays owed on the
// same backoff a refused sync uses.
//
// A flip waits for whatever is in flight. The native side hands batches to
// the index and reports later, so a delete issued beside a live sync can
// land before the batch it was meant to retract, and a sync issued beside a
// live clear can be wiped by it. Neither completion says which operation it
// belonged to, so the honest order is to let the one in flight finish first.
struct Indexing {
    enum class Action { None, Clear, Sync };

    // `wanted` is the catalog's signature, or nothing when there isn't a
    // catalog to offer yet. Clearing doesn't need one.
    Action step(bool enabled, std::optional<std::size_t> wanted, int64_t now,
                SyncOutcome outcome) {
        if (!enabled_.has_value() || *enabled_ != enabled) {
            enabled_ = enabled;
            gate_.reset();
            awaiting_clear_ = false;
            cleared_ = false;
            stopped_ = false;
            failures_ = 0;
            not_before_ = 0;
            settling_ = outcome == SyncOutcome::Indexing;
        }
        if (settling_) {
            if (outcome == SyncOutcome::Indexing) return Action::None;
            settling_ = false;
        }
        if (enabled) {
            if (!wanted.has_value()) return Action::None;
            return gate_.should_sync(*wanted, now, outcome) ? Action::Sync
                                                            : Action::None;
        }
        if (awaiting_clear_) {
            switch (outcome) {
                case SyncOutcome::Indexing:
                case SyncOutcome::Idle:
                    // Idle is also what a bare developer executable reports,
                    // where the clear was a no-op and nothing will answer.
                    // Waiting is right either way, and it never re-issues.
                    return Action::None;
                case SyncOutcome::Ready:
                case SyncOutcome::NonBundled:
                    awaiting_clear_ = false;
                    cleared_ = true;
                    break;
                case SyncOutcome::Error:
                case SyncOutcome::PersistentError:
                    awaiting_clear_ = false;
                    ++failures_;
                    if (outcome == SyncOutcome::PersistentError ||
                        failures_ >= kRetryMaxAttempts)
                        stopped_ = true;
                    else
                        not_before_ = now + retry_delay(failures_);
                    break;
            }
        }
        if (cleared_ || stopped_ || now < not_before_) return Action::None;
        awaiting_clear_ = true;
        return Action::Clear;
    }

   private:
    SyncGate gate_;
    std::optional<bool> enabled_;
    bool settling_ = false;
    bool awaiting_clear_ = false;
    bool cleared_ = false;
    bool stopped_ = false;
    int failures_ = 0;
    int64_t not_before_ = 0;
};

}  // namespace hanabi::spotlight
