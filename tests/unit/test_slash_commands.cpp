#include <cmath>
#include <cstdio>
#include <string>

#include "../../src/ui/slash_commands.h"
#include "../../src/ui/slash_rank.h"

namespace sl = hanabi::slash;
namespace sr = hanabi::slash_rank;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

int main() {
    std::printf("=== test_slash_commands ===\n");
    CHECK(sl::all().size() == 19);
    CHECK(sl::all().front().name == "new" && sl::all().back().name == "fast");
    for (const char* name : {"clear", "rename", "feedback", "mode", "compact", "fast"})
        CHECK(sl::find(name) != nullptr);
    CHECK(sl::find("model")->arg == "<name | default>");
    CHECK(sl::completion(*sl::find("model")) == "/model ");
    CHECK(sl::completion(*sl::find("clear")) == "/clear");
    const auto title = sl::parse("/title Ship notes\nstart with the ledger");
    CHECK(title.args == "Ship notes\nstart with the ledger");
    CHECK(!sl::parse("/code-review").known);  // skills pass through in the composer

    sl::Context live;
    live.live = live.writable = live.owner = true;
    live.capabilities_advertised = true;
    live.capabilities = {"exec_v1", "fast_command_v1", "fork_with_prompt_v1",
                         "ingress_commands_v1", "rename_v1", "control_mode_switch_v1"};
    CHECK(sl::refusal("clear", live).empty());
    CHECK(sl::refusal("fast", live).empty());
    CHECK(sl::refusal("mode", live) == "Mode only applies to Claude Code sessions.");
    live.running = true;
    CHECK(sl::refusal("compact", live) == "Wait for the current run to finish.");
    live.running = false;
    live.capabilities.pop_back();
    live.capabilities.erase(live.capabilities.begin() + 1);  // no fast advert
    CHECK(sl::refusal("fast", live) == "This server does not support /fast.");
    sl::Context fresh;
    CHECK(sl::refusal("queue", fresh) == "Open a session first.");
    CHECK(sl::refusal("new", fresh).empty() && sl::refusal("title", fresh).empty());
    sl::Context reader = live;
    reader.writable = false;
    CHECK(sl::refusal("issue", reader).empty());  // read-only included
    CHECK(sl::refusal("btw", reader).empty());
    CHECK(sl::refusal("queue", reader) == "This session is read-only.");
    CHECK(sl::ghost("/queue ", live) == "then run the tests");
    CHECK(sl::ghost("/queue t", live).empty());
    CHECK(sl::ghost("/queue ", fresh).empty());

    using sr::Kind;
    std::vector<sr::Row> rows = {
        {Kind::Skill, "code-review", "", "skill", "Skill", "", -1, 0, 3},
        {Kind::Template, "code-review", "", "mine", "Template", "", -1, 0, 2},
        {Kind::Builtin, "compact", "", "", "Built-in", "", -1, 0, 1},
        {Kind::Builtin, "clear", "", "", "Unavailable", "Open a session first.", -1, 99, 0},
        {Kind::Skill, "review-diff", "", "", "Skill", "", -1, 0, 4},
    };
    const auto shadowed = sr::rank(rows, "code");
    CHECK(shadowed.size() == 1 && shadowed[0].kind == Kind::Template);
    const auto ranked = sr::rank(rows, "c");
    CHECK(!ranked.empty() && ranked.back().name == "clear");  // unavailable last
    CHECK(sr::match_class("code-review", "review") == 2);
    CHECK(sr::match_class("code-review", "coderev") == 3);
    CHECK(sr::match_class("code-review", "zzz") == -1);
    CHECK(std::abs(sr::decayed(8, 1000, 1000 + 10 * 86400) - 4) < 0.001);
    if (failures == 0) { std::printf("OK\n"); return 0; }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
