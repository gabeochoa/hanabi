#pragma once

// Previous Day and Next Day over a transcript's timestamps. The target is
// the first message of the neighbouring local day that actually has one, so
// a quiet weekend doesn't cost three presses, and the ends stop rather than
// wrap. The caller says what a day is, because local time is the reader's
// fact and a test shouldn't have to borrow the machine's zone.

#include <cstdint>
#include <optional>
#include <vector>

namespace hanabi::day_jump {

template <typename DayOf>
std::optional<int> target(const std::vector<std::int64_t>& stamps, int here,
                          int delta, DayOf day_of) {
    if (stamps.empty() || delta == 0) return std::nullopt;
    here = here < 0 ? (delta > 0 ? 0 : static_cast<int>(stamps.size()) - 1) : here;
    if (here >= static_cast<int>(stamps.size())) here = static_cast<int>(stamps.size()) - 1;
    // An unstamped row borrows the nearest stamped neighbour's day, because
    // tool rows and notices don't all carry a time of their own.
    const auto day_at = [&](int i) -> std::optional<std::int64_t> {
        for (int j = i; j >= 0; --j)
            if (stamps[static_cast<std::size_t>(j)] > 0)
                return day_of(stamps[static_cast<std::size_t>(j)]);
        for (int j = i + 1; j < static_cast<int>(stamps.size()); ++j)
            if (stamps[static_cast<std::size_t>(j)] > 0)
                return day_of(stamps[static_cast<std::size_t>(j)]);
        return std::nullopt;
    };
    const auto here_day = day_at(here);
    if (!here_day) return std::nullopt;
    if (delta > 0) {
        for (int i = here + 1; i < static_cast<int>(stamps.size()); ++i)
            if (const auto d = day_at(i); d && *d > *here_day) return i;
        return std::nullopt;
    }
    int first_of_previous = -1;
    for (int i = here - 1; i >= 0; --i) {
        const auto d = day_at(i);
        if (!d || *d >= *here_day) continue;
        if (first_of_previous >= 0 && d != day_at(first_of_previous)) break;
        first_of_previous = i;
    }
    if (first_of_previous < 0) return std::nullopt;
    return first_of_previous;
}

}  // namespace hanabi::day_jump
