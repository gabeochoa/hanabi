#pragma once

// The mock's counters, for the frame loop that prints them.
//
// main.cpp used to include mock_client.h whole -- 6,000 lines of fixture --
// to install an RSS reader, release a held stream, and print two summaries
// at exit, and config.cpp compiled it because config.cpp constructed a
// MockClient. The fixture has its own unit now (mock_client.cpp). These are
// the questions the rest of the app actually asks it, answered there.
// Scripts still reach the mock through e2e_commands.h, which is test code and
// can afford the header.

#include <cstddef>
#include <memory>

namespace api {
class Client;
// The offline fixture, constructed in the unit that compiles it.
std::unique_ptr<Client> make_mock_client();
}  // namespace api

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
