#include <cstdio>
#include <string>
#include <vector>

#include "../../src/api/cold_catalog.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

static api::SessionSummary row(const std::string& id,
                               const std::string& title) {
    api::SessionSummary s;
    s.id = id;
    s.title = title;
    s.updated_at = 100;
    s.server_archived_at_ms = 5000;
    s.preview = "a preview long enough to leave the small string";
    s.origin_application = "somewhere";
    return s;
}

int main() {
    api::ColdCatalog cold;
    std::vector<api::SessionSummary> rows;
    for (int i = 0; i < 2000; ++i)
        rows.push_back(row("id-" + std::to_string((i * 37) % 2000),
                           "title " + std::to_string((i * 37) % 2000)));
    cold.replace_rows(std::move(rows));
    CHECK(cold.size() == 2000);
    CHECK(cold.mapped());  // on disk, not a heap copy wearing the name
    CHECK(cold.find("id-1234") && cold.find("id-1234")->title == "title 1234");
    CHECK(cold.find("id-1234")->preview ==
          "a preview long enough to leave the small string");
    CHECK(!cold.find("id-9999"));
    CHECK(!cold.contains(""));

    // A scan reads catalog order and hands back whole rows.
    std::size_t seen = 0;
    std::string first;
    cold.scan_rows([&](const api::SessionSummary& s) {
        if (seen == 0) first = s.id;
        ++seen;
    });
    CHECK(seen == 2000 && first == "id-0");

    std::size_t baseSeen = 0;
    cold.scan_base([&](const api::ColdCatalog::Entry& e) {
        if (!e.row.preview.empty()) ++baseSeen;
    });
    CHECK(baseSeen == 2000);
    CHECK(cold.base_generation() == cold.generation());

    // Deltas win over the file: a change, a removal and a new row.
    const auto gen = cold.generation();
    cold.upsert(row("id-10", "renamed"));
    cold.erase("id-11");
    cold.upsert(row("id-new", "new"));
    cold.erase("id-absent");
    CHECK(cold.generation() > gen);
    CHECK(cold.size() == 2000);
    CHECK(cold.find("id-10")->title == "renamed");
    CHECK(!cold.find("id-11"));
    CHECK(cold.find("id-new")->title == "new");
    seen = 0;
    bool saw11 = false;
    cold.scan_rows([&](const api::SessionSummary& s) {
        ++seen;
        saw11 = saw11 || s.id == "id-11";
    });
    CHECK(seen == 2000 && !saw11);

    // The next whole catalog rewrites the file and forgets the overlay.
    cold.replace_rows({row("only", "only")});
    CHECK(cold.size() == 1 && cold.find("only") && !cold.find("id-new"));
    cold.clear();
    CHECK(cold.empty() && !cold.find("only"));

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
