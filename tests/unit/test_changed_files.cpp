#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ui/changed_files.h"

namespace cf = hanabi::changed_files;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

struct E { bool writesWhole; };
struct F { std::string path; std::vector<E> edits; };

int main() {
    std::printf("=== test_changed_files ===\n");
    CHECK(cf::mark_of(F{"a", {{true}}}) == cf::Mark::Written);
    CHECK(cf::mark_of(F{"a", {{true}, {true}}}) == cf::Mark::Written);
    CHECK(cf::mark_of(F{"a", {{false}}}) == cf::Mark::Modified);
    CHECK(cf::mark_of(F{"a", {{true}, {false}}}) == cf::Mark::Modified);
    CHECK(cf::mark_of(F{"a", {}}) == cf::Mark::Modified);
    CHECK(cf::letter(cf::Mark::Written) == 'W' && cf::letter(cf::Mark::Modified) == 'M');
    CHECK(cf::mark_tip(cf::Mark::Written).find("overwrite") != std::string_view::npos);
    CHECK(cf::mark_tip(cf::Mark::Modified) == "Edited in place this session");
    CHECK(cf::group_of("src/worker/retry.rs") == cf::Group::Code);
    CHECK(cf::group_of("src/worker/retry_test.rs") == cf::Group::Tests);
    CHECK(cf::group_of("tests/unit/test_x.cpp") == cf::Group::Tests);
    CHECK(cf::group_of("docs/api-parity.md") == cf::Group::Docs);
    CHECK(cf::group_of("README") == cf::Group::Docs);
    CHECK(cf::group_of("notes.txt") == cf::Group::Docs);
    CHECK(cf::group_of("src/Testimony.h") == cf::Group::Code);
    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
