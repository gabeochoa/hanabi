#include <cstdio>
#include <string>

#include "../../src/api/synced_preferences.h"

static int failures = 0;
static int checks = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        ++checks;                                                 \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace sy = api::synced;
using sy::json;

// A document carrying fields this build models beside fields it does not,
// nested ones included. The field spellings below are canonical JSON, so a
// dump that differs by a byte is a field the merge rewrote.
static const char* kAnswer = R"({
  "exists": true,
  "preferences": {"notifications": {"sound": "two-tone", "turnComplete": "background"},
                  "autocompactPct": 0},
  "synced": {
    "notifications": {
      "sound": "soft-chime",
      "turnComplete": "open",
      "meetingReminderLead": 10,
      "messageSound": "off",
      "appToasts": true,
      "inAppWaiting": false,
      "inAppFinished": true,
      "desktopFinished": {"experiment": "q", "levels": [1, 2.5, null]},
      "aFieldFromNextYear": {"nested": ["x", {"y": -3}], "flag": true}
    },
    "listView": {
      "sortOrder": "oldest",
      "pinnedSection": true,
      "density": "compact",
      "collapsed": {"spaces": ["a", "b"]},
      "anotherNewField": 42
    },
    "busyFollowups": "queue",
    "busyFollowupsChosen": true,
    "autocompactPct": 75,
    "defaultHarness": "native",
    "defaultModel": "some-model",
    "defaultEffort": "high",
    "gateOverrides": {"show-qr-code": true}
  }
})";

int main() {
    const auto read = sy::parse_read(kAnswer);
    CHECK(read.has_value());
    const json doc = read->doc;

    // `synced`, never `preferences`: the filled-in copy says the chime is
    // two-tone and the boundary is Auto, and neither is a choice.
    CHECK(sy::autocompact_pct(doc) == 75);
    CHECK(doc["notifications"]["sound"] == "soft-chime");

    // A login page is not "chose nothing", and neither is a proxy error.
    CHECK(!sy::parse_read("<html>sign in</html>").has_value());
    CHECK(!sy::parse_read(R"({"error":"nope"})").has_value());
    CHECK(!sy::parse_read("[]").has_value());
    // No row at all is a real answer with an empty document.
    const auto none = sy::parse_read(R"({"exists":false,"preferences":{}})");
    CHECK(none.has_value() && !none->exists && none->doc.empty());

    // Adoption: any tone is on, and background/open are both notify.
    CHECK(sy::notification_choices(doc).chime == true);
    CHECK(sy::notification_choices(doc).finished == true);
    const json quiet = json::parse(R"({"notifications":{"sound":"off"}})");
    CHECK(sy::notification_choices(quiet).chime == false);
    CHECK(!sy::notification_choices(quiet).finished.has_value());  // never chose
    CHECK(!sy::notification_choices(json::object()).chime.has_value());

    // THE MERGE. Move one switch; every other field survives byte for byte,
    // including fields this build has never heard of and nested values.
    {
        const auto body = sy::notifications_body(doc, false, std::nullopt);
        CHECK(body.has_value());
        const json& next = (*body)["notifications"];
        CHECK(next["sound"] == "off");
        CHECK(next["turnComplete"].dump() == "\"open\"");
        CHECK(next["meetingReminderLead"].dump() == "10");
        CHECK(next["messageSound"].dump() == "\"off\"");
        CHECK(next["appToasts"].dump() == "true");
        CHECK(next["inAppWaiting"].dump() == "false");
        CHECK(next["inAppFinished"].dump() == "true");
        CHECK(next["desktopFinished"].dump() ==
              R"({"experiment":"q","levels":[1,2.5,null]})");
        CHECK(next["aFieldFromNextYear"].dump() ==
              R"({"flag":true,"nested":["x",{"y":-3}]})");
        CHECK(next.size() == doc["notifications"].size());
        // Only the key that moved rides the body: a PUT replaces what it
        // names, so naming listView here could only lose something.
        CHECK(body->size() == 1);
    }

    // Turning a switch back on restores what the account carried rather
    // than flattening it to this build's default.
    {
        const json theirs = json::parse(
            R"({"notifications":{"sound":"soft-chime","turnComplete":"open"}})");
        // Already on in both spellings: nothing to say.
        CHECK(!sy::notifications_body(theirs, true, true).has_value());
        const json off = json::parse(R"({"notifications":{"sound":"off","turnComplete":"off"}})");
        const auto body = sy::notifications_body(off, true, true);
        CHECK((*body)["notifications"]["sound"] == "two-tone");
        CHECK((*body)["notifications"]["turnComplete"] == "background");
    }

    // A switch nobody moved says nothing, however far this Mac's default
    // sits from the account. This is what stops a fresh install from
    // pushing its defaults over a choice made on the web.
    CHECK(!sy::notifications_body(doc, std::nullopt, std::nullopt).has_value());
    CHECK(!sy::notifications_body(json::object(), std::nullopt, std::nullopt).has_value());
    // A held object in an unknown shape is refused, not replaced.
    CHECK(!sy::notifications_body(json::parse(R"({"notifications":"loud"})"), true,
                                  std::nullopt)
               .has_value());

    // The sort order moves only in shared spellings, and the whole list
    // view rides the write.
    {
        CHECK(sy::adopted_sort_order(doc, "activity") == "oldest");
        CHECK(!sy::adopted_sort_order(doc, "oldest").has_value());
        CHECK(!sy::adopted_sort_order(doc, "newest").has_value());  // kept here
        const json manual = json::parse(R"({"listView":{"sortOrder":"manual"}})");
        CHECK(!sy::adopted_sort_order(manual, "activity").has_value());

        const auto body = sy::sort_order_body(doc, "activity");
        CHECK(body.has_value());
        const json& next = (*body)["listView"];
        CHECK(next["sortOrder"] == "activity");
        CHECK(next["density"].dump() == "\"compact\"");
        CHECK(next["collapsed"].dump() == R"({"spaces":["a","b"]})");
        CHECK(next["anotherNewField"].dump() == "42");
        CHECK(next.size() == doc["listView"].size());

        CHECK(!sy::sort_order_body(doc, "newest").has_value());  // no spelling
        CHECK(!sy::sort_order_body(doc, "oldest").has_value());  // already held
        // The default over an account that never chose records nothing.
        CHECK(!sy::sort_order_body(json::object(), "activity").has_value());
        CHECK(sy::sort_order_body(json::object(), "oldest").has_value());
    }

    // Pins: a stored field wins, a retired opt-in carries as on, and an
    // off chosen over that opt-in is stored so it wins from then on.
    CHECK(sy::pinned_section(doc) == true);
    const json retired = json::parse(R"({"gateOverrides":{"sidebar-pinned-groups":true}})");
    CHECK(sy::pinned_section(retired) == true);
    CHECK(!sy::pinned_section_body(retired, true).has_value());
    CHECK((*sy::pinned_section_body(retired, false))["listView"]["pinnedSection"] == false);

    // The follow-up mode: only the web's spellings, chosen carried apart.
    CHECK(sy::follow_up(doc).mode == "queue" && sy::follow_up(doc).chosen);
    CHECK(!sy::follow_up(json::parse(R"({"busyFollowups":"interrupt"})")).mode.has_value());
    CHECK(!sy::follow_up_body(doc, "queue").has_value());
    CHECK((*sy::follow_up_body(doc, "steer"))["busyFollowupsChosen"] == true);

    // Read-only facts stay sparse: blank is unpinned, Auto is unset.
    CHECK(sy::launch_default(doc).model == "some-model");
    CHECK(sy::launch_default(json::parse(R"({"defaultModel":"  "})")).empty());
    CHECK(!sy::autocompact_pct(json::parse(R"({"autocompactPct":0})")).has_value());
    CHECK(!sy::autocompact_pct(json::parse(R"({"autocompactPct":95})")).has_value());
    CHECK(!sy::autocompact_pct(json::parse(R"({"autocompactPct":"75"})")).has_value());

    // One PUT for several top-level keys, and nothing when nothing moved.
    CHECK(!sy::combine(std::nullopt, std::nullopt).has_value());
    const auto both = sy::combine(sy::notifications_body(doc, false, std::nullopt),
                                  sy::sort_order_body(doc, "activity"));
    CHECK(both.has_value() && both->size() == 2);

    if (failures != 0) {
        std::printf("FAILED (%d of %d checks)\n", failures, checks);
        return 1;
    }
    std::printf("OK (%d checks)\n", checks);
    return 0;
}
