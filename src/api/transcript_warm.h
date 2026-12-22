#pragma once

// Speculative transcript reads: what gets warmed, what gets swept, and how
// either one stops when the route will not answer.
//
// Two arms share one non-activating route and nothing else. The warmer
// reads the newest rows of a thread a notification just pointed at, and
// at idle the twenty most recent threads, into the transcript cache the
// window already paints from -- a never-opened thread went from about
// 2.2 s to about 0.1 s in the reference's measurement. The backfill sweeps
// the words of everything inside the server's retention window into
// search digests, because an index built only from opened transcripts
// covered 4 of 707 conversations by content there.
//
// Every bound is the reference's, and the failure rules matter more than
// the counts: a sweep with no cutoff made 61,027 failing requests against
// a route answering 401, several a second, indefinitely. So a round ends
// after ten consecutive failures, one re-mint a round recovers the expired
// credential, and the abandoned-round backoff spaces the retries without
// ever stopping for the launch. A 404 is not evidence about the round --
// the catalog can list a session whose journal is gone -- so it neither
// counts nor gets asked again at the same head.
//
// Pure decisions over summaries and clocks. The loader owns the threads,
// the gates and the disk.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "types.h"

namespace api::warm {

// The warmer.
inline constexpr std::size_t kMaxAlertWarm = 3;
inline constexpr std::size_t kRecencyLimit = 20;
inline constexpr int kHistoryLimit = 200;
inline constexpr double kPolitenessSecs = 0.25;
inline constexpr int kWarmMaxFailures = 3;
inline constexpr double kWarmBackoffBaseSecs = 30;
inline constexpr double kWarmBackoffCapSecs = 300;
inline constexpr double kWarmFailedCooldownSecs = 600;
inline constexpr double kIdleSecs = 30;

// The backfill.
inline constexpr double kWindowDays = 28;
inline constexpr int kBackfillConcurrency = 2;
inline constexpr int kMaxEventsPerSession = 4000;
inline constexpr int kBackfillMaxFailures = 10;
inline constexpr double kFirstRoundBackoffSecs = 30;
inline constexpr double kMaxRoundBackoffSecs = 300;
inline constexpr int kZeroYieldThreshold = 10;
inline constexpr double kCoverageCompleteAbove = 0.9;

inline double warm_backoff(int level, double jitter) {
    const double raw =
        kWarmBackoffBaseSecs * std::pow(2.0, std::clamp(level, 0, 16));
    return std::min(kWarmBackoffCapSecs, raw * jitter);
}
inline double round_backoff(int abandoned_rounds) {
    return std::min(kMaxRoundBackoffSecs,
                    kFirstRoundBackoffSecs *
                        std::pow(2.0, std::max(abandoned_rounds, 1) - 1));
}

struct WarmRecord {
    std::int64_t through_seq = 0;
    double at = 0;
};

// The newest `limit` distinct rows the predicate does not exclude, newest
// first by (clock, id), in one pass keeping a sorted window. A catalog
// that arrives newest first asks the predicate about the window plus one
// row for each exclusion, not about the whole fleet.
template <typename Excluded>
std::vector<SessionSummary> newest_rows(
    const std::vector<SessionSummary>& rows, std::size_t limit,
    Excluded&& excluded,
    const std::function<void(
        const std::function<void(const SessionSummary&)>&)>& coldScan = {}) {
    if (limit == 0) return {};
    const auto newer = [](const SessionSummary& a, const SessionSummary& b) {
        const std::int64_t ca = a.last_event_unix_ms.value_or(0);
        const std::int64_t cb = b.last_event_unix_ms.value_or(0);
        return ca != cb ? ca > cb : a.id > b.id;
    };
    std::vector<SessionSummary> top;
    top.reserve(limit + 1);
    const auto consider = [&](const SessionSummary& row) {
        if (top.size() == limit && !newer(row, top.back())) return;
        const auto twin = std::find_if(top.begin(), top.end(), [&](const auto& r) {
            return r.id == row.id;
        });
        if (twin != top.end() && !newer(row, *twin)) return;
        if (excluded(row)) return;
        if (twin != top.end()) top.erase(twin);
        std::size_t at = top.size();
        while (at > 0 && newer(row, top[at - 1])) --at;
        top.insert(top.begin() + static_cast<std::ptrdiff_t>(at), row);
        if (top.size() > limit) top.pop_back();
    };
    for (const SessionSummary& row : rows) consider(row);
    if (coldScan) coldScan(consider);
    return top;
}

// Which of `candidates` a warm should read. Open beats everything -- the
// socket has the rows and a cache write from here would race the session's
// own -- and a thread warmed through this head needs nothing, however old
// the warm is. `failed` cools the recency arm only; an alert is a reader
// about to click, so it passes an empty map.
inline std::vector<SessionSummary> warm_queue(
    std::vector<SessionSummary> candidates,
    const std::unordered_set<std::string>& open,
    const std::unordered_map<std::string, WarmRecord>& warm,
    const std::unordered_set<std::string>& queued,
    const std::unordered_map<std::string, double>& failed, double now,
    std::size_t limit) {
    std::erase_if(candidates, [&](const SessionSummary& s) {
        if (open.count(s.id) != 0 || queued.count(s.id) != 0) return true;
        if (auto it = failed.find(s.id);
            it != failed.end() && now - it->second < kWarmFailedCooldownSecs)
            return true;
        if (auto it = warm.find(s.id);
            it != warm.end() && it->second.through_seq >= s.last_seq)
            return true;
        return false;
    });
    if (candidates.size() > limit) candidates.resize(limit);
    return candidates;
}

// What a round does after a session it could not read.
enum class BackfillStep { RemintAndRetry, SkipSession, AbandonRound };

inline BackfillStep backfill_step(bool auth_failure, int failures,
                                  bool remint_used) {
    if (auth_failure && !remint_used) return BackfillStep::RemintAndRetry;
    return failures >= kBackfillMaxFailures ? BackfillStep::AbandonRound
                                             : BackfillStep::SkipSession;
}

// What a backfill round needs from a row, and nothing else. It used to
// copy whole summaries -- tens of thousands of them live, held for as
// long as the round ran -- to read an id, a sequence and the storage
// modes at the end.
struct BackfillCandidate {
    std::string id;
    std::int64_t last_seq = 0;
    std::int64_t last_event_unix_ms = 0;
    bool child = false;
    std::optional<std::vector<std::string>> control_modes;
    bool control_modes_unreadable = false;
    // The probe the cache's admission check reads.
    [[nodiscard]] SessionSummary admission_row() const {
        SessionSummary s;
        s.id = id;
        s.control_modes = control_modes;
        s.control_modes_unreadable = control_modes_unreadable;
        return s;
    }
};

// The sessions this round should ask about, newest first. Children only
// when the reader turned them on: a child's words are not reachable from
// the default search, and fetching them sized the index by a corpus
// nobody could query. Open threads are out too, since their socket streams
// every event and their own save keeps the cache current.
template <typename Current>
std::vector<BackfillCandidate> backfill_candidates(
    const std::vector<SessionSummary>& roots,
    const std::vector<SessionSummary>& children, bool sweeps_children,
    std::int64_t cutoff_ms, const std::unordered_map<std::string, std::int64_t>& barren,
    const std::unordered_set<std::string>& open, Current&& current,
    const std::function<void(
        const std::function<void(const SessionSummary&)>&)>& coldScan = {},
    const std::function<void(
        const std::function<void(const SessionSummary&)>&)>& coldChildScan =
        {}) {
    std::vector<BackfillCandidate> out;
    const auto consider = [&](const SessionSummary& s) {
        if (open.count(s.id) != 0) return;
        if (!s.last_event_unix_ms || *s.last_event_unix_ms < cutoff_ms) return;
        if (auto it = barren.find(s.id);
            it != barren.end() && s.last_seq <= it->second)
            return;  // asked at this head, answered with nothing
        if (current(s.id, s.last_seq)) return;
        out.push_back({s.id, s.last_seq, *s.last_event_unix_ms,
                       !s.parent_id.empty(), s.control_modes,
                       s.control_modes_unreadable});
    };
    for (const auto& s : roots) consider(s);
    if (coldScan) coldScan(consider);
    if (sweeps_children) {
        for (const auto& s : children) consider(s);
        // An archived child's words are as searchable as a live one's
        // once the reader turned children on.
        if (coldChildScan) coldChildScan(consider);
    }
    std::sort(out.begin(), out.end(), [](const BackfillCandidate& a,
                                         const BackfillCandidate& b) {
        if (a.child != b.child) return !a.child;
        return a.last_event_unix_ms > b.last_event_unix_ms;
    });
    return out;
}

// What search says about itself. Silence is a claim -- the index is
// current -- so every state that is not that has a sentence, including
// the round that read cleanly and found nothing, which is the shape a
// broken read takes and the one a blank line hides best.
struct CoverageState {
    bool running = false;
    std::size_t done = 0;
    std::size_t total = 0;
    std::optional<double> next_attempt;
    std::string last_failure;
    int read_nothing = 0;
    std::size_t indexed = 0;
    std::size_t catalog = 0;
};

inline std::string coverage_line(const CoverageState& s, double now) {
    if (s.running && s.total > 0)
        return "Still indexing conversations \xe2\x80\x94 " +
               std::to_string(s.done) + " of " + std::to_string(s.total) + " read";
    const std::string because =
        s.last_failure.empty() ? "the server could not be read." : s.last_failure;
    if (s.next_attempt && *s.next_attempt > now) {
        const long minutes =
            std::max(1L, static_cast<long>(std::ceil((*s.next_attempt - now) / 60)));
        return "Searching titles only \xe2\x80\x94 indexing paused: " + because +
               " Retrying in " + std::to_string(minutes) + "m.";
    }
    if (s.read_nothing >= kZeroYieldThreshold)
        return "Searching titles only \xe2\x80\x94 Hanabi read " +
               std::to_string(s.read_nothing) +
               " conversation(s) and found no text in any of them. That is a "
               "bug in Hanabi, not an empty archive.";
    if (s.catalog > 0 &&
        s.indexed < static_cast<std::size_t>(s.catalog * kCoverageCompleteAbove))
        return "Searching the messages of " + std::to_string(s.indexed) + " of " +
               std::to_string(s.catalog) +
               " conversations \xe2\x80\x94 the rest by title only.";
    return {};
}

}  // namespace api::warm
