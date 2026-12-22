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

    // Children by parent, answered by the file's parent index with the
    // overlay riding on top: a count a sidebar row can ask every frame,
    // and one parent's rows when somebody opens the fold.
    {
        api::ColdCatalog kids;
        const auto kid = [](const char* id, const char* parent, int order) {
            api::SessionSummary r = row(id, id);
            r.parent_id = parent;
            r.catalog_order = order;
            return r;
        };
        kids.replace_rows({kid("a1", "p1", 0), kid("b1", "p2", 1),
                           kid("a2", "p1", 2), row("root", "root"),
                           kid("a3", "p1", 4)});
        CHECK(kids.child_count("p1") == 3);
        CHECK(kids.child_count("p2") == 1);
        CHECK(kids.child_count("nobody") == 0);
        CHECK(kids.child_count("") == 0);
        const auto a = kids.children_of("p1");
        CHECK(a.size() == 3 && a[0].id == "a1" && a[1].id == "a2" &&
              a[2].id == "a3");
        // A delta moves a child, removes one and delivers a new one at
        // the head. Counts and rows follow without a rewrite.
        kids.upsert(kid("a2", "p2", 2));
        kids.erase("a3");
        kids.upsert(kid("a0", "p1", -1));
        CHECK(kids.child_count("p1") == 2);
        CHECK(kids.child_count("p2") == 2);
        const auto moved = kids.children_of("p1");
        CHECK(moved.size() == 2 && moved[0].id == "a0" &&
              moved[1].id == "a1");
        // The packed probe reads the same facts an unpack would, and a
        // refused set is still a refusal through it.
        api::SessionSummary guarded = kid("g", "p1", 9);
        guarded.title = "a guarded title";
        guarded.hidden = true;
        guarded.last_event_unix_ms = 123456;
        guarded.attached_nodes = {"one", "two"};
        guarded.control_modes = std::vector<std::string>{"sensitive"};
        std::size_t probes = 0;
        bool saw = false;
        kids.upsert(guarded);  // overlay, in memory, as refused rows are
        kids.scan_packed([&](std::string_view packed) {
            ++probes;
            const auto probe = api::catalog_packed::probe(packed);
            if (probe.id == "g") {
                saw = true;
                CHECK(probe.title == "a guarded title");
                CHECK(probe.parent_id == "p1" && probe.catalog_order == 9);
                CHECK(probe.hidden && probe.refuses_storage);
                CHECK(probe.last_event_unix_ms == 123456);
                CHECK(probe.attached_nodes == 2);
            }
        });
        CHECK(saw && probes == kids.size());
    }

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
