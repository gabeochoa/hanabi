#include <cstdio>
#include <string>

#include "../../src/util/release_notes.h"

static int failures = 0;
#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__);         \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

namespace rn = hanabi::release_notes;

int main() {
    // A reader on 0.2.0 whose install jumped to 0.4.0 is owed the offered
    // version and the one they skipped. The draft for 0.5.0 rides in the
    // same file, as it would if somebody copied it there by mistake, and
    // it must not exist as far as the app is concerned.
    const rn::Manifest m = rn::parse(R"({
      "format": 1,
      "releases": [
        {"version":"0.3.0","date":"2026-12-24","status":"published",
         "highlights":[{"text":"Settle finished threads","beta":false,"pull_request":15},
                       {"text":"Send chords","beta":true}],
         "fixes":4,"contributors":["Gabe Ochoa"],
         "source":{"compare_url":"https://example.invalid/compare/a...b"}},
        {"version":"0.5.0","date":"2027-01-04","status":"draft",
         "highlights":[{"text":"Unreviewed guess","beta":false}],"fixes":0},
        {"version":"0.2.0","date":"2026-12-20","status":"published",
         "highlights":[{"text":"Search","beta":false}],"fixes":55},
        {"version":"0.4.0","date":"2026-12-28","status":"published",
         "highlights":[{"text":"Split diffs","beta":false,"pull_request":16}],
         "fixes":1,"contributors":["Gabe Ochoa","Ada Example"],
         "source":{"compare_url":"file:///tmp/not-a-link"}},
        {"version":"0.4.0","date":"2026-12-29","status":"published",
         "highlights":[{"text":"A duplicate nobody should see twice","beta":false}]},
        {"version":"not-a-version","date":"2026-12-29","status":"published",
         "highlights":[{"text":"Unorderable","beta":false}]}
      ]})");
    CHECK(m.loaded);
    CHECK(m.releases.size() == 3);
    CHECK(m.releases.front().version == "0.4.0");

    const auto owed = rn::owed(m, "0.2.0");
    CHECK(owed.size() == 2);
    CHECK(owed.size() == 2 && owed[0]->version == "0.4.0");
    CHECK(owed.size() == 2 && owed[1]->version == "0.3.0");
    CHECK(rn::owed(m, "0.4.0").empty());   // a rebuild owes no invented notes
    CHECK(rn::owed(m, "garbage").empty());
    CHECK(rn::owed(m, "0.2.9").size() == 2);
    CHECK(rn::owed(m, "0.10.0").empty());  // numeric, not lexicographic

    CHECK(owed.size() == 2 &&
          rn::highlight_text(owed[1]->highlights[1]) == "Send chords (beta)");
    CHECK(owed.size() == 2 && owed[0]->compare_url.empty());  // https only
    CHECK(owed.size() == 2 && !owed[1]->compare_url.empty());
    CHECK(owed.size() == 2 &&
          rn::credit_line(*owed[0]) == "1 fix; thanks to Gabe Ochoa, Ada Example.");

    // Unreadable stays a sentence, never a crash or a blank promise.
    const rn::Manifest bad = rn::parse("{not json");
    CHECK(!bad.loaded && !bad.error.empty() && bad.releases.empty());
    const rn::Manifest future = rn::parse(R"({"format":2,"releases":[]})");
    CHECK(!future.loaded && !future.error.empty());

    CHECK(rn::version_key("0.2.0").has_value());
    CHECK(!rn::version_key("0.2").has_value());
    CHECK(!rn::version_key("0.2.0-beta").has_value());
    CHECK(!rn::version_key("").has_value());

    if (failures) std::printf("%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
