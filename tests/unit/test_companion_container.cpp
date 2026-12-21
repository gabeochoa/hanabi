#include <cstdio>
#include <string>

#include "../../src/ecs/companion_container.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace c = ecs::companion_container;

int main() {
    std::printf("=== test_companion_container ===\n");
    c::Record r;
    r.open_payload(c::entity_payload('D', "1"));
    r.open_payload(c::entity_payload('T', "2"));
    r.open_payload(c::entity_payload('D', "1"));
    CHECK(r.tabs.size() == 2 && r.active == 0);  // reopening doesn't move a chip
    r.close_tab(0);
    CHECK(r.tabs.size() == 1 && r.active == 0 && r.showing()->number == "2");
    r.close_tab(0);
    CHECK(r.tabs.empty() && !r.open);

    for (int i = 0; i < 8; ++i) r.open_payload(c::entity_payload('D', std::to_string(i)));
    r.active = 0;
    r.open_payload(c::entity_payload('D', "99"));
    CHECK(r.tabs.size() == 8);
    CHECK(r.tabs.front().number == "0");       // the showing tab survives
    CHECK(r.showing()->number == "99");

    c::Record bundle;
    for (int i = 0; i < 7; ++i) bundle.open_payload(c::entity_payload('D', std::to_string(i)));
    CHECK(!bundle.open_bundle({c::entity_payload('T', "1"), c::entity_payload('T', "2")}));
    CHECK(bundle.tabs.size() == 7);  // whole or not at all

    // Routing: the default reader gets the split pane for a diff, a stored
    // off still wins, and Cmd always means the browser.
    CHECK(c::route('D', "split", std::nullopt, true, false) == c::Destination::Split);
    CHECK(c::route('D', "split", false, true, false) == c::Destination::Browser);
    CHECK(c::route('T', "split", false, true, false) == c::Destination::Split);
    CHECK(c::route('D', "browser", true, true, false) == c::Destination::Browser);
    CHECK(c::route('T', "overlay", std::nullopt, true, true) == c::Destination::Browser);
    CHECK(c::route('T', "overlay", std::nullopt, true, false) == c::Destination::Overlay);
    // Tasks carry the diffs' exception and only their own: off sends a task
    // to the browser whatever the posture, leaves diffs and projects where
    // they were, and on doesn't overrule a browser destination.
    CHECK(c::route('T', "split", std::nullopt, false, false) == c::Destination::Browser);
    CHECK(c::route('T', "overlay", std::nullopt, false, false) == c::Destination::Browser);
    CHECK(c::route('D', "split", std::nullopt, false, false) == c::Destination::Split);
    CHECK(c::route('P', "split", std::nullopt, false, false) == c::Destination::Split);
    CHECK(c::route('T', "browser", std::nullopt, true, false) == c::Destination::Browser);
    CHECK(c::route('T', "split", std::nullopt, false, true) == c::Destination::Browser);

    CHECK(c::stage_height(0, 700, 56) == c::kStageRail + 56);
    CHECK(c::stage_height(1, 700, 56) == 350);
    CHECK(c::stage_height(2, 700, 56) == 370);

    api::ArtifactRef ref;
    ref.id = "art-1"; ref.version = "v2"; ref.file = "report.md";
    ref.media_type = "text/plain"; ref.size_bytes = 123; ref.local_path = "/cache/x";
    c::Records records;
    records["t1"].open_payload(c::artifact_payload(ref, "report.md"));
    records["t1"].open_payload(c::entity_payload('T', "42"));
    records["t1"].posture = c::Posture::Focus;
    records["t1"].width = 520;
    const auto back = c::decode(c::encode(records));
    CHECK(back.size() == 1 && back.at("t1").tabs.size() == 2);
    CHECK(back.at("t1").tabs[0].ref.version == "v2");
    CHECK(back.at("t1").tabs[0].ref.local_path.empty());
    CHECK(back.at("t1").posture == c::Posture::Split);  // Focus never survives a relaunch
    CHECK(back.at("t1").width == 520 && back.at("t1").active == 1);
    CHECK(c::decode("not json").empty());
    CHECK(c::decode(R"({"t":{"tabs":[{"artifact":false,"kind":"D","number":""}],"width":99999}})").empty());

    if (failures == 0) { std::printf("OK\n"); return 0; }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
