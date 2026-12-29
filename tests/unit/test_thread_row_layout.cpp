#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ui/thread_row_layout.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace rows = hanabi::thread_rows;
using rows::Item;
using rows::Lane;

int main() {
    std::printf("=== test_thread_row_layout ===\n");

    // Somebody who never opens the editor keeps the row they had.
    const rows::Layout fresh = rows::default_layout();
    CHECK(!fresh.two_line());
    CHECK(fresh.first == std::vector<Item>({Item::Subagents, Item::Age}));
    CHECK(fresh.hidden.size() == 6);

    // A round trip keeps the lanes and the order inside them.
    rows::Layout made = rows::move(fresh, Item::Model, Lane::Second, 0);
    made = rows::move(made, Item::Changes, Lane::Second, 0);
    made = rows::move(made, Item::Age, Lane::Second, 99);
    made = rows::move(made, Item::Machines, Lane::First, 0);
    CHECK(made.two_line());
    CHECK(made.second ==
          std::vector<Item>({Item::Changes, Item::Model, Item::Age}));
    CHECK(made.first == std::vector<Item>({Item::Machines, Item::Subagents}));
    CHECK(rows::decode(rows::encode(made)) == made);

    // Dropping an item where it already stands changes nothing, and a
    // place past the end puts it last rather than losing it.
    CHECK(rows::move(made, Item::Model, Lane::Second, 1) == made);
    CHECK(rows::move(made, Item::Changes, Lane::Second, 99).second.back() ==
          Item::Changes);

    // A file from another build: an item this one doesn't know goes, a
    // duplicate keeps its first place, and one nobody mentioned arrives
    // hidden instead of growing the row on update.
    const rows::Layout odd = rows::decode(
        "first:model,branch,age;second:model;hidden:folder");
    CHECK(odd.first == std::vector<Item>({Item::Model, Item::Age}));
    CHECK(odd.second.empty());
    CHECK(rows::lane_of(odd, Item::Changes) == Lane::Hidden);
    CHECK(odd.first.size() + odd.second.size() + odd.hidden.size() == 8);
    CHECK(rows::decode("") == fresh);
    CHECK(rows::decode("nonsense") == fresh);
    CHECK(rows::decode("first:;second:;hidden:").hidden.size() == 8 ||
          rows::decode("first:;second:;hidden:") == fresh);

    // Facts name themselves honestly. A conversation nobody has opened
    // has no file count at all, which isn't the same as zero.
    rows::Learned facts;
    CHECK(rows::changes_label(facts, true).empty());
    CHECK(rows::changes_label(facts, false).empty());
    facts.files = 0;
    CHECK(rows::changes_label(facts, true).empty());
    CHECK(rows::changes_label(facts, false) == "No files changed");
    facts.files = 1;
    facts.additions = 12;
    facts.deletions = 3;
    CHECK(rows::changes_label(facts, true) == "1 file +12 \xe2\x88\x92" "3");
    facts.files = 4;
    CHECK(rows::changes_label(facts, true).rfind("4 files", 0) == 0);
    CHECK(rows::model_label(facts).empty());
    facts.model = "model-a";
    CHECK(rows::model_label(facts) == "model-a");
    facts.effort = "high";
    CHECK(rows::model_label(facts) == "model-a \xc2\xb7 high");
    CHECK(rows::machines_label({"cli:orchard", "shared-mac"}) ==
          "orchard, shared-mac");
    CHECK(rows::machines_label({}).empty());
    CHECK(rows::folder_name("/work/orchards/") == "orchards");
    CHECK(rows::folder_name("orchards") == "orchards");
    CHECK(rows::folder_name("/") == "/");

    // Earlier facts win the room, later ones go whole, and the preview
    // gives up space before a model name loses its tail.
    CHECK(rows::fit_widths({50, 50, 50}, 120, 4) ==
          std::vector<float>({50, 50, 0}));
    CHECK(rows::fit_widths({200, 50}, 160, 4, 0) ==
          std::vector<float>({106, 50}));
    // Under its floor the preview goes rather than reading as a stump.
    CHECK(rows::fit_widths({200, 90}, 120, 4, 0) ==
          std::vector<float>({0, 90}));
    CHECK(rows::fit_widths({50}, 0, 4) == std::vector<float>({0}));
    CHECK(rows::fit_widths({}, 100, 4).empty());

    if (failures != 0) std::printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
