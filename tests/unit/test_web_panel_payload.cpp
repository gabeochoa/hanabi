// What a Browser tab names, and everything it refuses to name.
//
// The round trip is the easy half. The half worth a test is that a
// hand-edited layout can't aim a panel at another origin, carry a query
// where a sign-in code would hide, or spell one tab two ways -- and that
// asking for another copy always lands on a copy nobody is holding.

#include <cstdio>
#include <string>
#include <vector>

#include "../../src/core/surface_tabs.h"
#include "../../src/core/web_panel_payload.h"

static int g_failures = 0;
#define CHECK(...)                                                     \
    do {                                                                \
        if (!(__VA_ARGS__)) {                                                  \
            std::printf("  FAIL: %s (line %d)\n", #__VA_ARGS__, __LINE__);     \
            ++g_failures;                                               \
        }                                                               \
    } while (0)

using namespace hanabi::web_panel;

static bool round_trip(const Payload& payload) {
    const auto encoded = encode_payload(payload);
    if (!encoded) return false;
    const auto back = parse_payload(*encoded);
    if (!back || !(*back == payload)) return false;
    // And through the surface id, which percent-encodes whatever would end
    // the value and caps what comes back off disk.
    const std::string id =
        ecs::model::surface_tab_id(ecs::model::Surface::Browser, *encoded);
    const auto ref = ecs::model::surface_ref_of(id);
    if (!ref || ref->surface != ecs::model::Surface::Browser) return false;
    const auto again = parse_payload(ref->payload);
    return again && *again == payload;
}

int main() {
    std::printf("test_web_panel_payload\n");

    CHECK(round_trip({"notes", "", 1, ""}));
    CHECK(round_trip({"notes", "spaces", 1, ""}));
    CHECK(round_trip({"notes", "spaces", 2, ""}));
    CHECK(round_trip({"notes", "", 1, "/thread/abc-123"}));
    CHECK(round_trip({"notes", "", 3, "/thread/abc-123"}));
    // A path may carry the separators the fields before it use, and the
    // characters the surface id has to encode.
    CHECK(round_trip({"my.notes_1", "", 2, "/a;b/c+d/e=f/g&h/%20i"}));
    CHECK(encode_payload({"notes", "spaces", 1, ""}) == "notes;l:spaces");
    CHECK(encode_payload({"notes", "spaces", 2, ""}) == "notes;l:spaces;n:2");
    CHECK(encode_payload({"notes", "", 2, "/thread/x"}) == "notes;n:2;p:/thread/x");

    // One spelling per tab, fields in their one order, each at most once.
    for (const char* bad : {"", ";l:home", "notes;n:1", "notes;n:02",
                            "notes;n:0", "notes;n:1000", "notes;n:2x",
                            "notes;n:", "notes;l:", "notes;l:home;l:away",
                            "notes;n:2;n:3", "notes;n:2;l:home",
                            "notes;x:1", "notes;", "notes;l:home;p:/x",
                            "notes p", "notes/x", "notes;l:ho me",
                            "notes;p:", "notes;p:thread", "notes;p://elsewhere.example/x",
                            "notes;p:/x?code=secret", "notes;p:/x#fragment",
                            "notes;p:/x y", "notes;p:/x\\y", "notes;p:/%2",
                            "notes;p:/%zz", "notes;p:/\"x"})
        if (parse_payload(bad)) {
            std::printf("  FAIL: '%s' should refuse (line %d)\n", bad, __LINE__);
            ++g_failures;
        }
    CHECK(!encode_payload({"notes", "home", 1, "/x"}));
    CHECK(!encode_payload({"notes", "", 0, ""}));
    CHECK(!encode_payload({std::string(65, 'n'), "", 1, ""}));
    CHECK(!encode_payload({"notes", "", 1, "/" + std::string(320, 'a')}));
    CHECK(parse_payload("notes;p:/" + std::string(319, 'a')));

    // Another copy: the page itself when nobody holds it, then the first
    // number nobody holds, including one a closed tab gave back.
    const Payload home{"notes", "home", 1, ""};
    CHECK(fresh_instance(home, {}) == home);
    CHECK(fresh_instance(home, {home}) == Payload{"notes", "home", 2, ""});
    CHECK(fresh_instance(home, {home, {"notes", "home", 3, ""}}) ==
          Payload{"notes", "home", 2, ""});
    // A different link, a different panel and a copied path aren't this
    // page, however many of them are open.
    CHECK(fresh_instance(home, {{"notes", "spaces", 1, ""},
                                {"mail", "home", 1, ""},
                                {"notes", "", 1, "/thread/x"}}) == home);
    // The base's own number doesn't matter: copying the third copy asks
    // about the page, not about a fourth.
    CHECK(fresh_instance({"notes", "home", 3, ""}, {home}) ==
          Payload{"notes", "home", 2, ""});
    std::vector<Payload> every;
    for (int i = 1; i <= kMaxInstance; ++i) every.push_back({"notes", "home", i, ""});
    CHECK(!fresh_instance(home, every));
    CHECK(!fresh_instance({"notes", "", 1, "//x"}, {}));

    // Origins and routes.
    CHECK(origin_of("https://notes.example.com/spaces/abc?x=1#y") ==
          "https://notes.example.com");
    CHECK(origin_of("http://127.0.0.1:8792/a") == "http://127.0.0.1:8792");
    CHECK(!origin_of("notes.example.com/x"));
    CHECK(!origin_of("file:///tmp/x"));
    CHECK(!origin_of("https://user@notes.example.com/x"));
    CHECK(path_of("https://notes.example.com") == "/");
    CHECK(path_of("https://notes.example.com/a/b?x=1") == "/a/b");
    CHECK(entry_url("https://notes.example.com/deep/link?x=1", "/spaces") ==
          "https://notes.example.com/spaces");
    CHECK(!entry_url("https://notes.example.com/", "//elsewhere.example/x"));
    CHECK(!entry_url("https://notes.example.com/", "spaces"));

    // The page a view is on, only while it's still the panel's own.
    CHECK(same_origin_path("https://notes.example.com/", "https://notes.example.com/thread/x") ==
          "/thread/x");
    CHECK(same_origin_path("https://Notes.Example.com/", "https://notes.example.com/") == "/");
    CHECK(same_origin_path("http://127.0.0.1:8792/a", "http://127.0.0.1:8792/b") == "/b");
    CHECK(!same_origin_path("https://notes.example.com/", "https://sign-in.example.com/thread/x"));
    CHECK(!same_origin_path("https://notes.example.com/", "http://notes.example.com/thread/x"));
    CHECK(!same_origin_path("http://127.0.0.1:8792/", "http://127.0.0.1:8793/b"));
    // A redacted address carries no query. One that does wasn't redacted,
    // and its code doesn't belong in a layout file.
    CHECK(!same_origin_path("https://notes.example.com/",
                            "https://notes.example.com/callback?code=secret"));
    CHECK(!same_origin_path("https://notes.example.com/", "https://notes.example.com/a b"));
    CHECK(!same_origin_path("https://notes.example.com/", ""));

    if (g_failures == 0) std::printf("  ok\n");
    return g_failures == 0 ? 0 : 1;
}
