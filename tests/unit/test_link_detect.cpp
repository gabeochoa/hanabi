#include <cstdio>

#include "../../src/ui/link_find.h"

static int g_failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

int main() {
    using hanabi::links::find;
    auto ids = [](const std::string& t) {
        std::vector<std::string> out;
        for (const auto& l : find(t)) out.push_back(l.id);
        return out;
    };
    CHECK((ids("Landed D123456789; see T123456789.") == std::vector<std::string>{"D123456789", "T123456789"}));
    CHECK((ids("Tracked under PRJ1234567 for the program.") == std::vector<std::string>{"PRJ1234567"}));
    CHECK(ids("PRJ123 is too short").empty());
    CHECK(ids("xPRJ1234567 binds").empty());
    CHECK(ids("PRJ1234567x binds").empty());
    CHECK((ids("(PRJ1234567)") == std::vector<std::string>{"PRJ1234567"}));
    CHECK((ids("PRJ1234567 and T123") == std::vector<std::string>{"PRJ1234567", "T123"}));
    const auto l = find("see PRJ1234567.");
    CHECK(l.size() == 1 && l[0].off == 4 && l[0].len == 10);
    if (g_failures == 0) std::printf("OK\n");
    return g_failures == 0 ? 0 : 1;
}
