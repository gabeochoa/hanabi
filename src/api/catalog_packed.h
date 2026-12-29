#pragma once

// A catalog summary in one allocation, for the client's held copy.
//
// The app needs live summaries -- it draws them, overlays local facts on
// them and indexes them. The journal client doesn't. It holds the same
// catalog so a head poll can answer for rows beyond the head and a delta
// can preserve a tree the push omitted, and at live scale that second
// copy was well over a hundred thousand summaries, each with its own
// string allocations, beside the app's. Packed, a row is one short string
// the client unpacks only when somebody asks for the catalog.
//
// This is a private in-memory shape, not a file format: nothing here is
// written anywhere, so there's no version to keep readable.

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "types.h"

namespace api::catalog_packed {

namespace detail {
inline void put(std::string& out, const void* p, std::size_t n) {
    out.append(static_cast<const char*>(p), n);
}
template <typename T>
void put_num(std::string& out, T v) { put(out, &v, sizeof(v)); }
inline void put_text(std::string& out, std::string_view s) {
    put_num(out, static_cast<std::uint32_t>(s.size()));
    out.append(s);
}
struct Reader {
    std::string_view s;
    template <typename T>
    T num() {
        T v{};
        if (s.size() >= sizeof(v)) {
            std::memcpy(&v, s.data(), sizeof(v));
            s.remove_prefix(sizeof(v));
        }
        return v;
    }
    std::string text() {
        const std::size_t n = num<std::uint32_t>();
        std::string out(s.substr(0, n));
        s.remove_prefix(std::min(n, s.size()));
        return out;
    }
};
}  // namespace detail

inline std::string pack(const SessionSummary& s) {
    using namespace detail;
    std::string out;
    for (const std::int64_t v : {s.updated_at, s.last_seq, s.created_at,
                                 s.server_archived_at_ms,
                                 s.last_event_unix_ms.value_or(0),
                                 s.last_run_complete_unix_ms.value_or(0),
                                 s.parked_since_unix_ms.value_or(0)})
        put_num(out, v);
    for (const int v : {static_cast<int>(s.state), static_cast<int>(s.tag),
                        s.sub_agent_count, s.sub_agent_running_count,
                        s.working_descendants.value_or(0),
                        s.parked_descendants.value_or(0), s.catalog_order})
        put_num(out, v);
    std::uint32_t flags = 0;
    const bool bits[] = {s.starred, s.muted, s.title_is_human, s.frozen,
                         s.replies_paused, s.control_modes_unreadable,
                         s.hidden, s.asking, s.archive_override.has_value(),
                         s.archive_override.value_or(false),
                         s.working_descendants.has_value(),
                         s.parked_descendants.has_value(),
                         s.last_event_unix_ms.has_value(),
                         s.last_run_complete_unix_ms.has_value(),
                         s.parked_since_unix_ms.has_value(),
                         s.control_modes.has_value()};
    for (std::size_t i = 0; i < sizeof(bits); ++i)
        if (bits[i]) flags |= 1u << i;
    put_num(out, flags);
    for (const std::string_view v :
         {std::string_view(s.id), std::string_view(s.title),
          std::string_view(s.status), std::string_view(s.preview),
          std::string_view(s.folder), std::string_view(s.parent_id),
          std::string_view(s.forked_from),
          std::string_view(s.origin_application),
          std::string_view(s.space_group), std::string_view(s.web_folder),
          std::string_view(s.frozen_by), std::string_view(s.frozen_reason),
          std::string_view(s.parked_wait)})
        put_text(out, v);
    put_num(out, static_cast<std::uint32_t>(s.attached_nodes.size()));
    for (const auto& v : s.attached_nodes) put_text(out, v);
    put_num(out, static_cast<std::uint32_t>(
                     s.control_modes ? s.control_modes->size() : 0));
    if (s.control_modes)
        for (const auto& v : *s.control_modes) put_text(out, v);
    return out;
}

// A packed row's id without unpacking it: the fixed-width facts, then
// the id as the first length-prefixed text.
inline std::string_view packed_id(std::string_view packed) {
    constexpr std::size_t kFixed = 7 * 8 + 7 * 4 + 4;
    if (packed.size() < kFixed + 4) return {};
    std::uint32_t n = 0;
    std::memcpy(&n, packed.data() + kFixed, 4);
    return packed.substr(kFixed + 4,
                         std::min<std::size_t>(n, packed.size() - kFixed - 4));
}

// The few facts a whole-archive scan usually came for, read straight
// off the packed bytes. Unpacking a row allocates a string for every
// text it carries, and a scan that wants an id, a title and a clock --
// Spotlight rebuilding its catalog on a catalog delta, say -- paid
// that seventy thousand times to keep two thousand rows. The views
// point into the packed bytes, so they're good for exactly as long as
// the caller holds them.
struct Probe {
    std::string_view id, title, status, preview, folder, parent_id;
    std::string_view origin_application, space_group;
    std::int64_t updated_at = 0;
    std::int64_t last_seq = 0;
    std::int64_t created_at = 0;
    std::int64_t server_archived_at_ms = 0;
    std::int64_t last_event_unix_ms = 0;  // 0: the row carries none
    ThreadState state = ThreadState::Unknown;
    ThreadTag tag = ThreadTag::None;
    int sub_agent_count = 0;
    int catalog_order = 0;
    std::uint32_t attached_nodes = 0;
    // The node ids as they sit in the packed bytes, length-prefixed one
    // after another. Keeping the span rather than a vector of views is
    // what lets a whole-archive scan ask which machines a row is on
    // without allocating for every row that has one.
    std::string_view attached_node_bytes;
    std::optional<bool> archive_override;
    bool starred = false;
    bool muted = false;
    bool title_is_human = false;
    bool hidden = false;
    bool asking = false;
    bool refuses_storage = false;
};

namespace detail {
// One length-prefixed text, as a view, or skipped when `keep` is null.
inline std::string_view text_view(std::string_view& s) {
    if (s.size() < 4) return {};
    std::uint32_t n = 0;
    std::memcpy(&n, s.data(), 4);
    s.remove_prefix(4);
    const std::string_view out = s.substr(0, std::min<std::size_t>(n, s.size()));
    s.remove_prefix(out.size());
    return out;
}
template <typename T>
inline T take(std::string_view& s) {
    T v{};
    if (s.size() >= sizeof(v)) {
        std::memcpy(&v, s.data(), sizeof(v));
        s.remove_prefix(sizeof(v));
    }
    return v;
}
}  // namespace detail

inline Probe probe(std::string_view packed) {
    Probe out;
    std::string_view s = packed;
    out.updated_at = detail::take<std::int64_t>(s);
    out.last_seq = detail::take<std::int64_t>(s);
    out.created_at = detail::take<std::int64_t>(s);
    out.server_archived_at_ms = detail::take<std::int64_t>(s);
    const std::int64_t event = detail::take<std::int64_t>(s);
    (void)detail::take<std::int64_t>(s);
    (void)detail::take<std::int64_t>(s);
    out.state = static_cast<ThreadState>(detail::take<int>(s));
    out.tag = static_cast<ThreadTag>(detail::take<int>(s));
    out.sub_agent_count = detail::take<int>(s);
    for (int i = 0; i < 3; ++i) (void)detail::take<int>(s);
    out.catalog_order = detail::take<int>(s);
    const std::uint32_t flags = detail::take<std::uint32_t>(s);
    const auto bit = [&](int i) { return (flags >> i & 1u) != 0; };
    if (bit(12)) out.last_event_unix_ms = event;
    out.starred = bit(0);
    out.muted = bit(1);
    out.title_is_human = bit(2);
    out.hidden = bit(6);
    out.asking = bit(7);
    if (bit(8)) out.archive_override = bit(9);
    out.id = detail::text_view(s);
    out.title = detail::text_view(s);
    out.status = detail::text_view(s);
    out.preview = detail::text_view(s);
    out.folder = detail::text_view(s);
    out.parent_id = detail::text_view(s);
    (void)detail::text_view(s);  // forked_from
    out.origin_application = detail::text_view(s);
    out.space_group = detail::text_view(s);
    for (int i = 0; i < 4; ++i) (void)detail::text_view(s);
    out.attached_nodes = detail::take<std::uint32_t>(s);
    const std::string_view nodesStart = s;
    for (std::uint32_t i = 0; i < out.attached_nodes; ++i)
        (void)detail::text_view(s);
    out.attached_node_bytes =
        nodesStart.substr(0, nodesStart.size() - s.size());
    const std::uint32_t modes = detail::take<std::uint32_t>(s);
    // session_modes_refuse_storage, over the counts: an unreadable set,
    // or a set that arrived and isn't empty.
    out.refuses_storage = bit(5) || (bit(15) && modes > 0);
    return out;
}

// Every machine a probe is attached to, as views into the packed
// bytes. The walk stops where the span does, so a truncated record
// names the ids it actually holds and nothing past them.
template <typename Fn>
inline void each_attached_node(const Probe& row, Fn&& fn) {
    std::string_view s = row.attached_node_bytes;
    for (std::uint32_t i = 0; i < row.attached_nodes && !s.empty(); ++i)
        fn(detail::text_view(s));
}

// Just the parent: a binary search over the parent index asks this
// about a dozen rows for every sidebar row on screen, so it stops
// where the parent ends instead of walking the rest of the record.
inline std::string_view packed_parent(std::string_view packed) {
    constexpr std::size_t kFixed = 7 * 8 + 7 * 4 + 4;
    if (packed.size() < kFixed) return {};
    std::string_view s = packed.substr(kFixed);
    for (int i = 0; i < 5; ++i) (void)detail::text_view(s);
    return detail::text_view(s);
}

inline SessionSummary unpack(std::string_view packed) {
    detail::Reader r{packed};
    SessionSummary s;
    s.updated_at = r.num<std::int64_t>();
    s.last_seq = r.num<std::int64_t>();
    s.created_at = r.num<std::int64_t>();
    s.server_archived_at_ms = r.num<std::int64_t>();
    const std::int64_t event = r.num<std::int64_t>();
    const std::int64_t run = r.num<std::int64_t>();
    const std::int64_t parked = r.num<std::int64_t>();
    s.state = static_cast<ThreadState>(r.num<int>());
    s.tag = static_cast<ThreadTag>(r.num<int>());
    s.sub_agent_count = r.num<int>();
    s.sub_agent_running_count = r.num<int>();
    const int working = r.num<int>();
    const int parked_n = r.num<int>();
    s.catalog_order = r.num<int>();
    const std::uint32_t flags = r.num<std::uint32_t>();
    const auto bit = [&](int i) { return (flags >> i & 1u) != 0; };
    s.starred = bit(0); s.muted = bit(1); s.title_is_human = bit(2);
    s.frozen = bit(3); s.replies_paused = bit(4);
    s.control_modes_unreadable = bit(5); s.hidden = bit(6); s.asking = bit(7);
    if (bit(8)) s.archive_override = bit(9);
    if (bit(10)) s.working_descendants = working;
    if (bit(11)) s.parked_descendants = parked_n;
    if (bit(12)) s.last_event_unix_ms = event;
    if (bit(13)) s.last_run_complete_unix_ms = run;
    if (bit(14)) s.parked_since_unix_ms = parked;
    s.id = r.text(); s.title = r.text(); s.status = r.text();
    s.preview = r.text(); s.folder = r.text(); s.parent_id = r.text();
    s.forked_from = r.text(); s.origin_application = r.text();
    s.space_group = r.text(); s.web_folder = r.text();
    s.frozen_by = r.text(); s.frozen_reason = r.text();
    s.parked_wait = r.text();
    for (std::uint32_t i = 0, n = r.num<std::uint32_t>(); i < n; ++i)
        s.attached_nodes.push_back(r.text());
    std::vector<std::string> modes;
    for (std::uint32_t i = 0, n = r.num<std::uint32_t>(); i < n; ++i)
        modes.push_back(r.text());
    if (bit(15)) s.control_modes = std::move(modes);
    return s;
}

}  // namespace api::catalog_packed
