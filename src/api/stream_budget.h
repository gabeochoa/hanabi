#pragma once

// Byte budgets for the streams a client can fall behind on, and the small
// process-wide readout Debug shows for them.
//
// The three queues aren't interchangeable, so they don't share one drop rule:
//
//   * A held socket's unread frames are recoverable. A session socket only
//     wakes a catch-up read and the catalog has its poll, so past the budget
//     the connection ends and redials instead of letting strings accumulate
//     for as long as a server feels like writing. Commands don't take this
//     rule: one page reply may legitimately be larger than the whole budget,
//     and nobody is served by refusing the answer they asked for.
//   * Catalog pushes coalesce by thread. The existing one-second window
//     also flushes early once the pending rows carry enough bytes, which
//     keeps a burst from turning into one enormous fold.
//   * Reply text is never dropped. The frame takes a bounded number of
//     bytes at a time and leaves the rest queued, so a backlog spreads its
//     markdown and layout work over several frames instead of freezing one.
//
// Stats are counts and byte totals only. No frame, title, thread id or reply
// text is retained here, because a diagnostics panel is exactly the surface
// somebody screenshots.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace api::stream_budget {

// Held feeds normally sit at zero: their worker parses each frame as it
// lands. Eight mebibytes of unread strings means the worker has genuinely
// stopped keeping up, not that a server sent a busy second.
inline constexpr std::size_t kHeldSocketBytes = 8u << 20;
// About a screenful of catalog rows at ordinary widths. The one-second clock
// still governs quiet traffic; this only cuts a burst short.
inline constexpr std::size_t kCatalogPendingBytes = 512u << 10;
// Per displayed frame. At 60 frames a second this is roughly 3.7 MiB/s of
// new reply text, far above token rate, while still bounding cold backlog.
inline constexpr std::size_t kReplyDrainBytes = 64u << 10;

inline std::string byte_label(std::uint64_t bytes) {
    if (bytes < 1024) return std::to_string(bytes) + " B";
    if (bytes < 1024 * 1024)
        return std::to_string((bytes + 512) / 1024) + " KiB";
    const std::uint64_t tenths = (bytes * 10 + (512u << 10)) >> 20;
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) +
           " MiB";
}

struct Stats {
    std::atomic<std::uint64_t> held_peak_bytes{0};
    std::atomic<std::uint64_t> held_overflows{0};
    std::atomic<std::uint64_t> catalog_byte_flushes{0};
    std::atomic<std::uint64_t> catalog_rows_coalesced{0};
    std::atomic<std::uint64_t> catalog_peak_bytes{0};
    std::atomic<std::uint64_t> reply_peak_bytes{0};
    std::atomic<std::uint64_t> reply_budgeted_drains{0};
    std::atomic<std::uint64_t> reply_deltas_coalesced{0};
    std::atomic<std::uint64_t> reply_bytes_drained{0};
};

inline Stats& stats() {
    static Stats value;
    return value;
}

inline void note_peak(std::atomic<std::uint64_t>& peak, std::size_t bytes) {
    std::uint64_t seen = peak.load(std::memory_order_relaxed);
    while (seen < bytes &&
           !peak.compare_exchange_weak(seen, bytes, std::memory_order_relaxed)) {
    }
}

// The held socket's accounting, split from the socket so a test can cross
// the budget without allocating eight mebibytes or opening anything. The
// caller owns the lock it already holds around its queue.
struct HeldBacklog {
    std::size_t limit = 0;  // zero: a command connection, unbounded here
    std::size_t unread = 0;
    bool overflowed = false;

    // False means don't queue this frame. The queue closes with the overflow
    // as its reason, the worker drains what it already holds, then the
    // redial's catch-up or poll covers whatever followed.
    bool admit(std::size_t bytes) {
        if (overflowed) return false;
        if (limit != 0 && unread != 0 && bytes > limit - std::min(unread, limit)) {
            overflowed = true;
            stats().held_overflows.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        unread += bytes;
        if (limit != 0) note_peak(stats().held_peak_bytes, unread);
        return true;
    }
    void took(std::size_t bytes) {
        unread = bytes >= unread ? 0 : unread - bytes;
    }
};

struct Snapshot {
    std::uint64_t held_peak_bytes = 0;
    std::uint64_t held_overflows = 0;
    std::uint64_t catalog_byte_flushes = 0;
    std::uint64_t catalog_rows_coalesced = 0;
    std::uint64_t catalog_peak_bytes = 0;
    std::uint64_t reply_peak_bytes = 0;
    std::uint64_t reply_budgeted_drains = 0;
    std::uint64_t reply_deltas_coalesced = 0;
    std::uint64_t reply_bytes_drained = 0;
};

inline Snapshot snapshot() {
    const Stats& s = stats();
    return {s.held_peak_bytes.load(std::memory_order_relaxed),
            s.held_overflows.load(std::memory_order_relaxed),
            s.catalog_byte_flushes.load(std::memory_order_relaxed),
            s.catalog_rows_coalesced.load(std::memory_order_relaxed),
            s.catalog_peak_bytes.load(std::memory_order_relaxed),
            s.reply_peak_bytes.load(std::memory_order_relaxed),
            s.reply_budgeted_drains.load(std::memory_order_relaxed),
            s.reply_deltas_coalesced.load(std::memory_order_relaxed),
            s.reply_bytes_drained.load(std::memory_order_relaxed)};
}

inline void reset_for_test() {
    Stats& s = stats();
    s.held_peak_bytes = 0;
    s.held_overflows = 0;
    s.catalog_byte_flushes = 0;
    s.catalog_rows_coalesced = 0;
    s.catalog_peak_bytes = 0;
    s.reply_peak_bytes = 0;
    s.reply_budgeted_drains = 0;
    s.reply_deltas_coalesced = 0;
    s.reply_bytes_drained = 0;
}

}  // namespace api::stream_budget
