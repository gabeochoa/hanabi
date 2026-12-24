#pragma once

#include <array>
#include <cstdint>

namespace hanabi::message_index_limits {

// The accounted bytes the local message index may hold in memory: the
// token dictionary, the postings, and whatever lines stayed resident
// (search/message_index.h charges them). The default is the ceiling the
// index always had. A smaller choice trades coverage for memory, with
// the conversations admitted last giving up the room; a larger one lets
// a bigger catalog stay searchable. Choices rather than a free number,
// because the reader is picking how much memory search is worth, not
// tuning an allocator.
inline constexpr std::uint64_t kDefaultBytes = 96ull * 1024 * 1024;
inline constexpr std::array<std::uint64_t, 4> kChoices{
    16ull * 1024 * 1024,
    32ull * 1024 * 1024,
    kDefaultBytes,
    192ull * 1024 * 1024,
};

inline std::uint64_t normalize(std::uint64_t bytes) {
    for (const std::uint64_t choice : kChoices)
        if (bytes == choice) return bytes;
    return kDefaultBytes;
}

}  // namespace hanabi::message_index_limits
