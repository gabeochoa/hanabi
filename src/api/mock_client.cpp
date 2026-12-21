// The offline fixture, in a unit of its own.
//
// mock_client.h is 6,500 lines of sample sessions, and config.cpp used to be
// the file that compiled it because config.cpp constructs a MockClient. That
// made an edit to a config key rebuild the whole fixture, and an edit to a
// sample thread rebuild the config parser and both real clients it can
// reach. The factory and the counters the frame loop asks for live here now,
// beside the fixture they describe; config.cpp only names make_mock_client.
// The scripted-UI harness still includes the header directly, because its
// commands poke the fixture's internals and it's test code.

#include "mock_client.h"
#include "mock_hooks.h"

namespace api {

std::unique_ptr<Client> make_mock_client() {
    return std::make_unique<MockClient>();
}

namespace mock_hooks {

void set_seed_rss_reader(long (*reader)()) { MockClient::seed_rss_reader() = reader; }
void release_streams() { MockClient::release_streams(); }

LiveStats live_stats() {
    auto& st = MockClient::live_stats();
    return {st.full.load(), st.incremental.load(), st.rows.load()};
}

SeedFootprint seed_footprint() {
    const auto& fp = MockClient::seed_footprint();
    return {fp.totals.sessions, fp.totals.messages, fp.totals.text_bytes,
            fp.rss_delta_kb, fp.scale, fp.build_ms};
}

}  // namespace mock_hooks

}  // namespace api
