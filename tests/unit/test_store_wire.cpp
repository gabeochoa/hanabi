#include <cstdio>
#include <string>

#include "../../src/api/store_wire.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace st = api::store;
using json = nlohmann::json;

static json plugin() {
    return {{"api_version", 1},
            {"id", "thread-notes"},
            {"name", "Thread Notes"},
            {"version", "1.2.0"},
            {"summary", "A private note for the thread you are reading."},
            {"description", "Notes stay on this Mac."},
            {"author", "Example"},
            {"entry_url", "plugins/thread-notes/"},
            {"placements", {"panel", "sidebar", "picture_in_picture", "future_place"}},
            {"permissions", {"thread.read", "storage"}},
            {"tags", {"notes", "writing"}}};
}

static void test_store_urls_are_canonical_and_safe() {
    CHECK(st::canonical_store_url(" https://Example.COM:8443/store/ ") ==
          std::optional<std::string>("https://example.com:8443/store"));
    CHECK(st::canonical_store_url("http://127.0.0.1:8791/") ==
          std::optional<std::string>("http://127.0.0.1:8791"));
    CHECK(st::canonical_store_url("http://localhost:8791").has_value());
    // Clear text to anywhere else, credentials in a URL, and a query on a base
    // are all refused rather than repaired.
    CHECK(!st::canonical_store_url("http://example.com/store"));
    CHECK(!st::canonical_store_url("https://user:secret@example.com"));
    CHECK(!st::canonical_store_url("https://example.com/store?x=1"));
    CHECK(!st::canonical_store_url("https://example.com:99999"));
    CHECK(!st::canonical_store_url("file:///tmp/store"));
    CHECK(!st::canonical_store_url("example.com/store"));
}

static void test_manifest_resolution_and_refusals() {
    const std::string base = "https://example.com/store";
    const auto m = st::parse_manifest(plugin(), base);
    CHECK(m.has_value());
    if (m) {
        CHECK(m->entry_url == "https://example.com/store/plugins/thread-notes/");
        CHECK(m->placements.size() == 3);
        CHECK(m->placements[0] == st::Placement::Sidebar);  // registry order
        CHECK(m->asks("storage"));
    }
    json rooted = plugin();
    rooted["entry_url"] = "/apps/notes/?v=2";
    CHECK(st::parse_manifest(rooted, base)->entry_url == "https://example.com/apps/notes/?v=2");

    json unknown = plugin();
    unknown["permissions"] = {"thread.read", "files.delete"};
    CHECK(!st::parse_manifest(unknown, base));  // consent can't explain it
    json cleartext = plugin();
    cleartext["entry_url"] = "http://cdn.example.com/notes/";
    CHECK(!st::parse_manifest(cleartext, base));
    json newer = plugin();
    newer["api_version"] = 2;
    CHECK(!st::parse_manifest(newer, base));
    json nowhere = plugin();
    nowhere["placements"] = {"future_place"};
    CHECK(!st::parse_manifest(nowhere, base));

    const json catalog{{"plugins", json::array({plugin(), plugin(), unknown})}};
    const auto parsed = st::parse_catalog(catalog, base);
    CHECK(parsed && parsed->plugins.size() == 1 && parsed->rejected == 2);
    CHECK(!st::parse_catalog(json{{"items", json::array()}}, base));
}

static void test_search_and_versions() {
    const auto m = *st::parse_manifest(plugin(), "https://example.com");
    CHECK(st::matches(m, ""));
    CHECK(st::matches(m, "thread notes"));
    CHECK(st::matches(m, "WRITING private"));
    CHECK(!st::matches(m, "thread clock"));
    CHECK(st::compare_versions("1.10.0", "1.9.9") > 0);
    CHECK(st::compare_versions("1.0", "1.0.0") == 0);
    CHECK(st::compare_versions("2", "10") < 0);
}

static st::Install install(std::int64_t at, bool deleted = false) {
    st::Install i;
    i.store_url = "https://example.com/store";
    i.store_name = "Example Store";
    i.manifest = *st::parse_manifest(plugin(), i.store_url);
    i.placements = {st::Placement::Panel};
    i.consented_permissions = i.manifest.permissions;
    i.updated_at_ms = at;
    i.deleted = deleted;
    return i;
}

static void test_sync_merge_and_tombstones() {
    const std::string url = "https://example.com/store";
    st::SyncRecord remote{"thread-notes", "1.2.0", {st::Placement::Sidebar},
                          {"thread.read", "storage"}, 200, false};
    auto merge = st::merge_installs({install(100)}, url, {remote});
    CHECK(merge.apply.size() == 1 && merge.push.empty());

    remote.updated_at_ms = 50;
    merge = st::merge_installs({install(100)}, url, {remote});
    CHECK(merge.apply.empty() && merge.push.size() == 1);

    // A tie goes to the removal, in either direction.
    remote.updated_at_ms = 100;
    remote.deleted = true;
    merge = st::merge_installs({install(100)}, url, {remote});
    CHECK(merge.apply.size() == 1 && merge.apply[0].deleted);
    remote.deleted = false;
    merge = st::merge_installs({install(100, true)}, url, {remote});
    CHECK(merge.apply.empty() && merge.push.size() == 1 && merge.push[0].deleted);

    // Another store's copy of the same id is a different plugin.
    st::Install other = install(999);
    other.store_url = "https://other.example/store";
    merge = st::merge_installs({other}, url, {});
    CHECK(merge.apply.empty() && merge.push.empty());
    CHECK(st::parse_installs(json{{"installs", json::array({st::sync_record_json(remote)})}})
              ->size() == 1);
}

static void test_local_installs_round_trip_through_validation() {
    st::Install i = install(1234);
    i.placements = {st::Placement::Sidebar, st::Placement::PictureInPicture};
    const auto back = st::decode_installs(st::encode_installs({i}));
    CHECK(back.size() == 1);
    if (!back.empty()) {
        CHECK(back[0].manifest.entry_url == i.manifest.entry_url);
        CHECK(back[0].shows(st::Placement::Sidebar));
        CHECK(!back[0].shows(st::Placement::Panel));
    }
    // A grant that no longer covers the manifest pauses the plugin.
    i.consented_permissions = {"thread.read"};
    CHECK(!i.consent_covers_manifest());
    CHECK(!i.shows(st::Placement::Sidebar));
    CHECK(st::decode_installs("not json").empty());
    CHECK(st::decode_installs(R"([{"store_url":"http://example.com","manifest":{}}])").empty());
}

static void test_store_document() {
    const auto s = st::parse_store(
        json{{"api_version", 1},
             {"id", "example"},
             {"name", "Example Store"},
             {"capabilities", {{"install_sync", true}}}},
        "https://example.com/store");
    CHECK(s && s->install_sync && s->name == "Example Store");
    CHECK(!st::parse_store(json{{"api_version", 2}, {"id", "x"}, {"name", "X"}},
                           "https://example.com"));
}

int main() {
    test_store_urls_are_canonical_and_safe();
    test_manifest_resolution_and_refusals();
    test_search_and_versions();
    test_sync_merge_and_tombstones();
    test_local_installs_round_trip_through_validation();
    test_store_document();
    if (failures == 0) std::printf("test_store_wire: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
