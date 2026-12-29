// Goal controls stay inside what the server has actually agreed to:
// the attach's goal, the bare slash verbs a reader could type, and the
// durable echo that settles them. These checks pin the allowlist and
// the settlement, because the failure they prevent is a client that
// quietly grows an argument grammar or moves a chip on its own say-so.

#include <cstdio>
#include <string>

#include "../../src/api/goal_state.h"

namespace goal = hanabi::goal;
using nlohmann::json;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

static api::SessionGoal held(api::GoalPhase phase) {
    api::SessionGoal g;
    g.objective = "Ship a harvest batch that matches the ledger";
    g.done_when = "Every account reconciles";
    g.phase = phase;
    g.revision = 2;
    return g;
}

static json frame(const char* kind, long long seq, json event) {
    return {{"type", "frame"}, {"frame", kind}, {"seq", seq}, {"event", event}};
}

int main() {
    std::printf("=== test_goal_state ===\n");

    // One reader for the attach and the echo.
    const auto parsed = goal::from_json(json::parse(
        R"({"objective":"No spin","done_when":"tests pass","phase":"paused",)"
        R"("note":"waiting","set_by":"user","revision":3})"));
    CHECK(parsed && parsed->objective == "No spin" &&
          parsed->done_when == "tests pass" &&
          parsed->phase == api::GoalPhase::Paused && parsed->note == "waiting" &&
          parsed->set_by == "user" && parsed->revision == 3);
    CHECK(!goal::from_json(json::parse(R"({"phase":"invented"})")));
    const auto unknownPhase =
        goal::from_json(json::parse(R"({"objective":"x","phase":"invented"})"));
    CHECK(unknownPhase && unknownPhase->phase == api::GoalPhase::Unknown);
    CHECK(!goal::from_json(json::parse(R"("not a goal")")));
    // Types are checked, not coerced.
    CHECK(!goal::from_json(json::parse(R"({"objective":7,"revision":"3"})")));

    // The exact words, and only those words.
    CHECK(std::string(goal::text_for(goal::Verb::Pause)) == "/goal pause");
    CHECK(std::string(goal::text_for(goal::Verb::Resume)) == "/goal resume");

    // Controls follow the phase the server last reported.
    const auto active = goal::controls_for(held(api::GoalPhase::Active));
    CHECK(active.edit && active.verb == goal::Verb::Pause);
    const auto paused = goal::controls_for(held(api::GoalPhase::Paused));
    CHECK(paused.edit && paused.verb == goal::Verb::Resume);
    // A blocker isn't a pause: neither verb has recorded meaning here.
    const auto blocked = goal::controls_for(held(api::GoalPhase::Blocked));
    CHECK(blocked.edit && !blocked.verb);
    for (const auto phase : {api::GoalPhase::Completed, api::GoalPhase::Cleared,
                             api::GoalPhase::Unknown})
        CHECK(!goal::controls_for(held(phase)).any());
    api::SessionGoal bare = held(api::GoalPhase::Active);
    bare.objective.clear();
    CHECK(!goal::controls_for(bare).edit);

    // Edit carries the recorded objective shape, never an invented
    // `edit` argument.
    CHECK(goal::edit_text(held(api::GoalPhase::Active)) ==
          "/goal Ship a harvest batch that matches the ledger");
    CHECK(goal::edit_text(held(api::GoalPhase::Active)).find("edit") ==
          std::string::npos);

    // Settlement: only a durable goal_updated past the boundary is an
    // answer, and the goal it carries is the answer.
    const json echo = frame("durable", 11,
                            {{"type", "goal_updated"},
                             {"goal", {{"objective", "No spin"},
                                       {"phase", "paused"},
                                       {"revision", 4}}}});
    std::optional<api::SessionGoal> echoed;
    std::string refusal;
    CHECK(goal::settle(echo, 10, &echoed, &refusal) == goal::Settle::Echo);
    CHECK(echoed && echoed->phase == api::GoalPhase::Paused &&
          echoed->revision == 4);
    // History, a live partial, and the input's own echo settle nothing.
    CHECK(goal::settle(echo, 11, nullptr, nullptr) == goal::Settle::Ignore);
    CHECK(goal::settle(frame("live", 12, echo["event"]), 10, nullptr, nullptr) ==
          goal::Settle::Ignore);
    CHECK(goal::settle(frame("durable", 12,
                             {{"type", "user_input"}, {"text", "/goal pause"}}),
                       10, nullptr, nullptr) == goal::Settle::Ignore);
    CHECK(goal::settle(frame("durable", 12, {{"type", "goal_updated"}}), 10,
                       nullptr, nullptr) == goal::Settle::Ignore);
    CHECK(goal::settle(json::parse(R"({"type":"error","message":"no goal here"})"),
                       10, nullptr, &refusal) == goal::Settle::Refused);
    CHECK(refusal == "no goal here");
    CHECK(goal::settle(json::parse(R"({"type":"hello"})"), 10, nullptr, nullptr) ==
          goal::Settle::Ignore);

    if (failures == 0) std::printf("test_goal_state: OK\n");
    return failures == 0 ? 0 : 1;
}
