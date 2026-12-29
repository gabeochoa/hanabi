#pragma once

// The catalog as pages, a head, and pushes -- never as one whole ask.
//
// The reference measured a whole-snapshot ask at 18 MB and 24-48 s on a
// 20,000-row catalog, and a page over 16 MiB silently degrades to that same
// legacy read on most hosts. Hanabi asked for the whole catalog twice (the
// roots, then the children again) under a 30 s ceiling, which is the item
// most likely to make it look broken on a real account. What lives here is
// the policy half, with no socket in it: the page ask, the walk's bounds,
// the row fingerprint a head walk stops on, the breaker that stops asking
// a host that does not answer, and the batch a second of pushes folds into.
// The client owns the dials and the decoded rows.
//
// The bounds are the reference's, for the reference's reasons:
//
//   * 5,000 rows a page asked for (the server caps a page well under that
//     today, and a row bound means the same thing whatever it picks);
//   * 200,000 rows or 1,000 trips a walk, whichever comes first, so a
//     cursor that never ends is not a poll that never ends;
//   * a whole walk every ten minutes of the reader's presence, an hour of
//     wall clock at the outside, and a head walk in between;
//   * two fleet asks with no reply trip a ten-minute hold, during which
//     the paged list fallback is asked directly, then one probe.
//
// Cold records for archived threads are deliberately not here yet. The
// audit put them second, behind measuring Hanabi's own footprint, and the
// measurement (docs/perf/CATALOG.md) is the evidence that decides them.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"
#include "stream_budget.h"
#include "types.h"

namespace api::fleet {

using json = nlohmann::json;

inline constexpr int kPageLimit = 5000;
inline constexpr std::size_t kMaxRows = 200000;
inline constexpr std::size_t kMaxTrips = 1000;
// Per page, not per catalog. A whole catalog once needed this long; a page
// keeping it is a floor under a slow host, not a target.
inline constexpr int kReplyTimeoutSecs = 90;
inline constexpr double kWholeWalkPresenceSecs = 600;
inline constexpr double kWholeWalkWallSecs = 3600;
inline constexpr double kPollSecs = 60;
inline constexpr double kReconcileSecs = 600;
// The feed's opening page: the newest rows, window closed at the same
// count so nothing streams a backfill behind it.
inline constexpr int kFeedOpeningLimit = 200;
inline constexpr double kFeedCoalesceSecs = 1;
inline constexpr int kFeedMaxFailures = 8;
inline constexpr double kFeedMaxBackoffSecs = 60;
inline constexpr double kFeedShortLivedSecs = 30;

// The `page` half of an ask: {limit, window} first, {limit, cursor} after.
// The cursor is the previous reply's object, passed back verbatim -- its
// shape is the server's and this client never reads inside it.
inline json page_ask(int limit, const std::optional<json>& cursor,
                     bool close_window) {
    json page = {{"limit", limit}};
    if (cursor) page["cursor"] = *cursor;
    else if (close_window) page["window"] = limit;
    return page;
}

struct Page {
    std::vector<json> sessions;
    std::optional<json> cursor;
    std::optional<std::int64_t> total;
    // Cursor and total both absent: the server served the whole catalog
    // instead of a page. A feed installs that as a snapshot; a walk simply
    // has reached the end.
    [[nodiscard]] bool whole_snapshot() const { return !cursor && !total; }
};

inline std::optional<Page> page_from_reply(json msg) {
    if (!msg.is_object() || !msg.contains("sessions") ||
        !msg.at("sessions").is_array())
        return std::nullopt;
    Page out;
    for (auto& row : msg["sessions"]) out.sessions.push_back(std::move(row));
    if (msg.contains("cursor") && msg.at("cursor").is_object())
        out.cursor = std::move(msg["cursor"]);
    if (msg.contains("total") && msg.at("total").is_number_integer())
        out.total = msg.at("total").get<std::int64_t>();
    return out;
}

inline std::string row_id(const json& row) {
    if (!row.is_object() || !row.contains("session_id") ||
        !row.at("session_id").is_string())
        return {};
    return row.at("session_id").get<std::string>();
}

// The clock a row sorts by: activity first, the event clock second, the
// same reading summary_from_row makes.
inline std::optional<std::int64_t> recency_ms(const json& row) {
    for (const char* key : {"last_activity_unix_ms", "last_event_unix_ms"}) {
        if (!row.is_object() || !row.contains(key)) continue;
        const json& v = row.at(key);
        if (v.is_number_unsigned() &&
            v.get<std::uint64_t>() <=
                static_cast<std::uint64_t>(INT64_MAX))
            return static_cast<std::int64_t>(v.get<std::uint64_t>());
        if (v.is_number_integer() && v.get<std::int64_t>() >= 0)
            return v.get<std::int64_t>();
    }
    return std::nullopt;
}

// A fingerprint of one wire row, folded so key order cannot change it.
// The leaf count rides beside the hash: a false match serves a stale row
// silently, and a false miss only decodes it again.
struct RowDigest {
    std::uint64_t hash = 0;
    std::size_t leaves = 0;
    bool operator==(const RowDigest&) const = default;
};

namespace detail {
inline constexpr std::uint64_t kBasis = 0xcbf29ce484222325ull;
inline constexpr std::uint64_t kPrime = 0x100000001b3ull;
inline std::uint64_t text_into(const std::string& s, std::uint64_t h) {
    for (const unsigned char c : s) h = (h ^ c) * kPrime;
    return h;
}
inline std::uint64_t word_into(std::uint64_t w, std::uint64_t h) {
    for (int shift = 0; shift < 64; shift += 8)
        h = (h ^ ((w >> shift) & 0xff)) * kPrime;
    return h;
}
inline std::uint64_t mixed(std::uint64_t v) {
    std::uint64_t z = v + 0x9e3779b97f4a7c15ull;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}
inline std::uint64_t value_hash(const json& v, std::size_t& leaves) {
    if (v.is_string()) {
        ++leaves;
        return text_into(v.get<std::string>(), word_into(1, kBasis));
    }
    if (v.is_boolean()) {
        ++leaves;
        return word_into(v.get<bool>() ? 1 : 0, word_into(2, kBasis));
    }
    if (v.is_number()) {
        ++leaves;
        std::uint64_t h = word_into(3, kBasis);
        // The double's bits name every number the wire can carry here;
        // integers past 2^53 would collide in the double, so an integer
        // also folds its own bits.
        if (v.is_number_integer())
            h = word_into(static_cast<std::uint64_t>(v.get<std::int64_t>()), h);
        else if (v.is_number_unsigned())
            h = word_into(v.get<std::uint64_t>(), h);
        const double d = v.get<double>();
        std::uint64_t bits = 0;
        std::memcpy(&bits, &d, sizeof(bits));
        return word_into(bits, h);
    }
    if (v.is_object()) {
        std::uint64_t sum = 0;
        for (const auto& [key, member] : v.items())
            sum += mixed(value_hash(member, leaves) ^ text_into(key, kBasis));
        return word_into(v.size(), word_into(sum, word_into(4, kBasis)));
    }
    if (v.is_array()) {
        std::uint64_t h = word_into(v.size(), word_into(5, kBasis));
        for (const json& e : v) h = word_into(value_hash(e, leaves), h);
        return h;
    }
    ++leaves;  // null, and anything else
    return word_into(6, kBasis);
}
}  // namespace detail

inline RowDigest row_digest(const json& row) {
    RowDigest out;
    out.hash = detail::value_hash(row, out.leaves);
    return out;
}

// What a held row is known by, beyond its summary.
struct HeldMark {
    RowDigest digest;
    std::optional<std::int64_t> recency;
};

// Whether `held` names every row of `page` unchanged. Under a live feed
// (or while the reader is away) a row's own clock answers, because rows
// differ in some per-minute leaf every poll and the feed carries every
// real change; otherwise the whole fingerprint must match, since the
// walk is then the only witness.
using HeldLookup = std::function<std::optional<HeldMark>(std::string_view)>;

inline bool holds_unchanged(const std::vector<json>& page,
                            const HeldLookup& held, bool by_recency) {
    if (page.empty() || !held) return false;
    for (const json& row : page) {
        const std::string id = row_id(row);
        const auto mark = id.empty() ? std::nullopt : held(id);
        if (!mark) return false;
        if (by_recency && mark->recency && recency_ms(row)) {
            if (*mark->recency == *recency_ms(row)) continue;
            return false;
        }
        if (mark->digest != row_digest(row)) return false;
    }
    return true;
}
inline bool holds_unchanged(
    const std::vector<json>& page,
    const std::unordered_map<std::string, HeldMark>& held, bool by_recency) {
    return holds_unchanged(
        page,
        [&held](std::string_view id) -> std::optional<HeldMark> {
            const auto it = held.find(std::string(id));
            return it == held.end() ? std::nullopt : std::optional(it->second);
        },
        by_recency);
}

enum class WalkStop { RowBound, TripBound, EmptyPage, CaughtUp };
enum class Coverage { Whole, Head, Partial };

struct Walk {
    std::size_t pages = 0;
    std::size_t received = 0;
    std::size_t duplicates = 0;
    std::optional<WalkStop> stopped_early;  // absent: the server closed it
    [[nodiscard]] Coverage coverage() const {
        if (!stopped_early) return Coverage::Whole;
        return *stopped_early == WalkStop::CaughtUp ? Coverage::Head
                                                     : Coverage::Partial;
    }
};

// Follow cursors until the server closes one, or a bound says stop. The
// sink also gets the page's stated total, because growing a summary
// vector exactly a page at a time left every retired large allocation
// resident on macOS -- measured live, hundreds of megabytes of dirty
// malloc regions beside a heap that had already freed them.
// `fetch(cursor)` is the only thing here that touches a socket, so a test
// drives every exit without one. An error is the fetch's, passed through.
template <typename Fetch, typename Sink>
Result<Walk> walk_pages(Fetch&& fetch, Sink&& sink, const HeldLookup& held = {},
                        bool by_recency = false,
                        std::size_t max_rows = kMaxRows,
                        std::size_t max_trips = kMaxTrips) {
    Walk walk;
    std::optional<json> cursor;
    std::unordered_set<std::string> seen;
    while (true) {
        Result<Page> reply = fetch(cursor);
        if (!reply.ok) return Result<Walk>::failure(reply.error);
        Page& page = reply.value;
        walk.received += page.sessions.size();
        const bool empty = page.sessions.empty();
        const bool caught_up = holds_unchanged(page.sessions, held, by_recency);
        ++walk.pages;
        if (seen.empty() && page.total && *page.total > 0)
            seen.reserve(static_cast<std::size_t>(*page.total));
        // The sink decodes this page and lets its JSON die here. Holding
        // every page until the cursor closed looked harmless at the
        // fixture's few thousand rows; on the live catalog it kept well
        // over a hundred thousand nlohmann rows -- over a gigabyte of
        // heap and thirteen million blocks -- beside the summaries the
        // walk actually wanted, and the allocator never gave most of
        // those pages back.
        // An id seen on an earlier page wins over a later copy: rows are
        // recency-descending, so one that moved mid-walk can arrive twice.
        std::erase_if(page.sessions, [&](const json& row) {
            const std::string id = row_id(row);
            if (id.empty() || seen.insert(id).second) return false;
            ++walk.duplicates;
            return true;
        });
        sink(std::move(page.sessions), page.total);
        cursor = std::move(page.cursor);
        if (!cursor) return Result<Walk>::success(walk);
        if (empty) walk.stopped_early = WalkStop::EmptyPage;
        else if (caught_up) walk.stopped_early = WalkStop::CaughtUp;
        else if (walk.received >= max_rows) walk.stopped_early = WalkStop::RowBound;
        else if (walk.pages >= max_trips) walk.stopped_early = WalkStop::TripBound;
        if (walk.stopped_early) return Result<Walk>::success(walk);
    }
}

template<typename Fetch, typename Sink>
Result<Walk> walk_pages(Fetch&& fetch, Sink&& sink,
                        const std::unordered_map<std::string, HeldMark>* held,
                        bool by_recency = false,
                        std::size_t max_rows = kMaxRows,
                        std::size_t max_trips = kMaxTrips) {
    HeldLookup lookup;
    if (held != nullptr)
        lookup = [held](std::string_view id) -> std::optional<HeldMark> {
            const auto it = held->find(std::string(id));
            return it == held->end() ? std::nullopt : std::optional(it->second);
        };
    return walk_pages(std::forward<Fetch>(fetch), std::forward<Sink>(sink),
                      lookup, by_recency, max_rows, max_trips);
}

// A host whose fleet asks get no reply stops being asked for a while.
// Two timeouts trip it; the hold is ten minutes; then one probe, because
// a host whose board came back should not stay on the fallback forever.
struct AskBreaker {
    static constexpr int kTripAfter = 2;
    static constexpr double kHoldSecs = 600;
    int consecutive_no_reply = 0;
    std::optional<double> tripped_at;  // steady seconds

    [[nodiscard]] bool asks(double now) const {
        return !tripped_at || now - *tripped_at >= kHoldSecs;
    }
    void note_no_reply(double now) {
        if (++consecutive_no_reply >= kTripAfter) tripped_at = now;
    }
    void note_answered() {
        consecutive_no_reply = 0;
        tripped_at.reset();
    }
};

// A timeout or a close with nothing said is no reply; a typed server
// refusal is an answer, and must not trip the breaker.
inline bool no_reply(const std::string& error) {
    return error.find("timed out") != std::string::npos ||
           error.find("connection closed") != std::string::npos ||
           error.find("socket closed") != std::string::npos;
}

// How long the reader has had the app in front, summed. The poll keeps
// running in the background for notifications, and whole walks timed by
// the wall clock alone all land there.
struct Presence {
    double banked = 0;
    std::optional<double> since;  // absent while away, or before the first note
    void note(bool present, double now) {
        if (present) {
            if (!since) since = now;
        } else if (since) {
            banked += std::max(0.0, now - *since);
            since.reset();
        }
    }
    [[nodiscard]] bool is_present() const { return since.has_value(); }
    [[nodiscard]] double seconds(double now) const {
        return banked + (since ? std::max(0.0, now - *since) : 0.0);
    }
};

// Whether a whole walk still vouches for the rows a head walk would keep:
// an hour of wall clock is the floor either way, and inside it either the
// feed is delivering or the reader has been present under ten minutes.
inline bool whole_walk_vouches(double wall, double present, bool feed_live) {
    if (wall >= kWholeWalkWallSecs) return false;
    return feed_live || present < kWholeWalkPresenceSecs;
}

// One coalescing window of fleet pushes. A later upsert for an id replaces
// the earlier one, a removal drops a pending upsert, and an id removed
// then upserted again is one entry rather than one per push. Arrival
// order survives, because the fold is not the place to reorder the wire.
struct DeltaBatch {
    std::vector<json> upserts;
    std::vector<std::string> removed;
};

// Roughly what a row costs to hold and fold, without serialising it to find
// out. Strings dominate a catalog row by an order of magnitude; the small
// constants keep a row of tiny fields from reading as free.
inline std::size_t estimated_bytes(const json& value) {
    if (value.is_string()) return value.get_ref<const std::string&>().size() + 8;
    if (value.is_array()) {
        std::size_t total = 16;
        for (const json& item : value) total += estimated_bytes(item);
        return total;
    }
    if (value.is_object()) {
        std::size_t total = 16;
        for (const auto& [key, item] : value.items())
            total += key.size() + 8 + estimated_bytes(item);
        return total;
    }
    return 16;
}

class DeltaCoalescer {
   public:
    void add(std::vector<json> upserts, std::vector<std::string> removed) {
        for (json& row : upserts) {
            const std::string id = row_id(row);
            if (id.empty()) continue;
            if (ordered_.insert(id).second) order_.push_back(id);
            // A delta omits what did not change, so a key the earlier
            // push in this window carried survives the replacement.
            if (auto old = upserts_.find(id); old != upserts_.end()) {
                ++coalesced_;
                stream_budget::stats().catalog_rows_coalesced.fetch_add(
                    1, std::memory_order_relaxed);
                pending_bytes_ -= std::min(pending_bytes_, estimated_bytes(old->second));
                for (const char* key : {"activity", "tree"})
                    if (!row.contains(key) && old->second.contains(key))
                        row[key] = old->second.at(key);
            }
            pending_bytes_ += estimated_bytes(row);
            upserts_[id] = std::move(row);
            if (removed_ids_.erase(id) != 0)
                removed_.erase(std::remove(removed_.begin(), removed_.end(), id),
                               removed_.end());
        }
        for (const std::string& id : removed) {
            if (id.empty()) continue;
            if (auto old = upserts_.find(id); old != upserts_.end()) {
                pending_bytes_ -= std::min(pending_bytes_, estimated_bytes(old->second));
                upserts_.erase(old);
            }
            if (ordered_.insert(id).second) order_.push_back(id);
            if (removed_ids_.insert(id).second) removed_.push_back(id);
        }
        stream_budget::note_peak(stream_budget::stats().catalog_peak_bytes,
                                 pending_bytes_);
    }
    [[nodiscard]] bool empty() const { return upserts_.empty() && removed_.empty(); }
    [[nodiscard]] std::size_t pending_bytes() const { return pending_bytes_; }
    [[nodiscard]] std::size_t coalesced() const { return coalesced_; }
    // The clock governs quiet traffic, but bytes cut a burst short. Waiting
    // out the whole second would hand the fold exactly the enormous batch
    // coalescing exists to avoid.
    [[nodiscard]] bool over_budget() const {
        return pending_bytes_ >= stream_budget::kCatalogPendingBytes;
    }
    DeltaBatch take() {
        DeltaBatch out;
        for (const std::string& id : order_)
            if (auto it = upserts_.find(id); it != upserts_.end())
                out.upserts.push_back(std::move(it->second));
        out.removed = std::move(removed_);
        upserts_.clear();
        order_.clear();
        ordered_.clear();
        removed_.clear();
        removed_ids_.clear();
        pending_bytes_ = 0;
        coalesced_ = 0;
        return out;
    }

   private:
    std::unordered_map<std::string, json> upserts_;
    std::vector<std::string> order_;
    std::unordered_set<std::string> ordered_;
    std::vector<std::string> removed_;
    std::unordered_set<std::string> removed_ids_;
    std::size_t pending_bytes_ = 0;
    std::size_t coalesced_ = 0;
};

// The feed's redial backoff, before the caller's jitter: doubled per
// failure, capped at a minute. Eight failures give up until the next
// activation, because the poll still covers everything the feed would.
inline double feed_backoff_base(int failures) {
    return std::min(kFeedMaxBackoffSecs,
                    std::pow(2.0, std::max(0, failures - 1)));
}

}  // namespace api::fleet
