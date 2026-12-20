#pragma once

// The mock's counters, for the frame loop that prints them.
//
// main.cpp used to include mock_client.h whole -- 6,000 lines of fixture --
// to install an RSS reader, release a held stream, and print two summaries
// at exit. The fixture has to live somewhere, and it already does: config.cpp
// compiles it because config.cpp is what constructs a MockClient. These are
// the four questions the rest of the app actually asks it, answered there.
// Scripts still reach the mock through e2e_commands.h, which is test code and
// can afford the header.

#include <cstddef>

namespace api::mock_hooks {

// How the seed measures its own resident size, or nullptr for "don't".
void set_seed_rss_reader(long (*reader)());

// Let a held audit stream go, so its worker can finish and the process exit.
void release_streams();

struct LiveStats {
    long full = 0;
    long incremental = 0;
    long rows = 0;
};
LiveStats live_stats();

struct SeedFootprint {
    std::size_t sessions = 0;
    std::size_t messages = 0;
    std::size_t text_bytes = 0;
    long rss_delta_kb = -1;
    int scale = 1;
    double build_ms = 0.0;
};
SeedFootprint seed_footprint();

}  // namespace api::mock_hooks
