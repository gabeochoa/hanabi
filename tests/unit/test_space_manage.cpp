#include <cstdio>
#include <string>

#include "../../src/api/space_manage.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace sm = api::space_manage;
using json = nlohmann::json;

static json vars_of(const std::string& body) {
    const json b = json::parse(body);
    return json::parse(b["variables"].get<std::string>());
}

int main() {
    // Roster: admins (ADMIN and OWNER alike) first, then by name; a member
    // with no Person arm is kept but carries no person_id; the count is the server's.
    const json roster = json::parse(R"({"space_by_id":{"team_members":{"count":140,"edges":[
        {"role":"MEMBER","node":{"id":"n3","name":"zed","person_id":"300"}},
        {"role":"OWNER","node":{"id":"n2","name":"Yan","person_id":"200"}},
        {"role":"MEMBER","node":{"id":"n4","name":"Amy"}},
        {"role":"ADMIN","node":{"id":"n1","name":"Bo","person_id":"x1"}},
        {"role":"MEMBER","node":{"name":"no id"}}]}}})");
    const auto r = sm::parse_roster(roster);
    CHECK(r && r->total == 140 && r->members.size() == 4);
    CHECK(r && r->members[0].name == "Bo" && r->members[1].name == "Yan" && r->members[2].name == "Amy" &&
          r->members[3].name == "zed");
    CHECK(r && r->members[0].person_id.empty() && r->members[2].person_id.empty() && r->members[1].person_id == "200");
    CHECK(!sm::parse_roster(json{{"space_by_id", nullptr}}));
    CHECK(vars_of(sm::roster_body("4242"))["spaceId"] == "4242");
    // The read goes through the Space-scoped root, aliased to the key the
    // parser has always read. The generic root must not come back as a
    // field of its own: the server refuses it on a cache miss.
    {
        const std::string doc = sm::kRosterDoc;
        CHECK(doc.find("space_by_id(space_id: $spaceId)") !=
              std::string::npos);
        CHECK(doc.find("space_by_id(id:") == std::string::npos);
    }

    // Viewer person_id, validated.
    CHECK(sm::parse_viewer({{"viewer", {{"user", {{"id", "1001"}}}}}}) ==
          "1001");
    CHECK(sm::parse_viewer({{"viewer", {{"user", {{"id", "abc"}}}}}}).empty());

    // People search: worth it from two characters; a short last token closed.
    CHECK(!sm::worth_searching(" a ") && sm::worth_searching("dj"));
    CHECK(sm::normalize_query("DJ") == "DJ " && sm::normalize_query("Ana Lop") == "Ana Lop" &&
          sm::normalize_query("the owner O") == "the owner O " && sm::normalize_query("x ") == "x ");
    const json pv = vars_of(sm::people_body("DJ"));
    CHECK(pv["query"] == "DJ " && pv["types"][0] == "PERSON" && pv["filter"] == "PEOPLE_ONLY" &&
          pv["first"] == 6);
    const auto people = sm::parse_people(json::parse(R"({"people_search":{"results":{"nodes":[
        {"person_id":"100","title":"DJ Alvarez","subtitle":"Infra"},{"person_id":"bad","title":"Nope"},{"person_id":"101","title":""}]}}})"));
    CHECK(people && people->size() == 1 && (*people)[0].name == "DJ Alvarez" && (*people)[0].subtitle == "Infra");

    // Writes: variables, one spelling for every membership write, a cleared icon is null.
    CHECK(vars_of(sm::rename("1", "New").body)["data"]["name"] == "New");
    CHECK(vars_of(sm::rename("1", "New").body)["data"]["surface"] == "journal");
    CHECK(vars_of(sm::set_emoji("1", "").body)["data"]["emoji"].is_null());
    const json role = vars_of(sm::set_role("1", "2", true).body)["data"];
    CHECK(role["role_space_id"] == "1" && role["role_member_id"] == "2" && role["role"] == "ADMIN");
    CHECK(vars_of(sm::add_member("1", "2").body)["data"]["role"] == "MEMBER");
    CHECK(std::string(sm::archive("1").field) == "archive_space");

    // What was stored: never what was typed.
    CHECK(sm::stored(sm::Write::Rename, {{"space", {{"id", "1"}, {"name", "Stored"}}}}) == "Stored");
    CHECK(!sm::stored(sm::Write::Rename, {{"space", {{"id", "1"}}}}));
    CHECK(sm::stored(sm::Write::Emoji, {{"space", {{"id", "1"}, {"emoji", nullptr}}}}) == "");
    CHECK(!sm::stored(sm::Write::Archive, {{"space", {{"id", "1"}, {"is_archived", false}}}}));
    CHECK(sm::stored(sm::Write::Archive, {{"space", {{"id", "1"}, {"is_archived", true}}}}));
    CHECK(sm::stored(sm::Write::Role, {{"membership", {{"role", "ADMIN"}}}}) == "ADMIN");

    // Refusals: the server's own words, unless they are operator text or transport.
    CHECK(sm::refusal(sm::Write::Rename, "no data.update_space (Only admins can rename)") ==
          "Only admins can rename");
    CHECK(sm::is_denial("Only admins can rename") && !sm::is_denial("timeout"));
    CHECK(sm::refusal(sm::Write::Rename,
                      "no data.x (Field implementation threw an exception. Owned by operators: the server)") ==
          "Could not rename this Space.");
    CHECK(sm::refusal(sm::Write::Leave, "memory HTTP 503") == "Could not leave this Space.");
    // Photos: the variables, the uri, and only HTTPS public-looking hosts are fetched.
    const json phv = vars_of(sm::photo_body("100"));
    CHECK(phv["id"] == "100" && phv["size"] == 40);
    CHECK(sm::parse_photo_uri({{"profile_picture", {{"uri", "https://photos.example.test/v/p.jpg?oh=1&oe=2"}}}}) ==
          "https://photos.example.test/v/p.jpg?oh=1&oe=2");
    CHECK(sm::parse_photo_uri({{"profile_picture", nullptr}}).empty());
    std::string host, path;
    CHECK(sm::photo_url_ok("https://photos.example.test/v/p.jpg?oh=1", &host, &path) &&
          host == "photos.example.test" && path == "/v/p.jpg?oh=1");
    CHECK(!sm::photo_url_ok("http://photos.example.test/p.jpg", nullptr, nullptr));
    CHECK(!sm::photo_url_ok("https://localhost/p.jpg", nullptr, nullptr));
    CHECK(!sm::photo_url_ok("https://127.0.0.1/p.jpg", nullptr, nullptr));
    CHECK(!sm::photo_url_ok("https://intranet/p.jpg", nullptr, nullptr));
    CHECK(!sm::photo_url_ok("https://photos.example.test:8443/p.jpg", nullptr, nullptr));
    CHECK(!sm::photo_url_ok("https://user@photos.example.test/p.jpg", nullptr, nullptr));
    CHECK(sm::initial_of("  ana lopez") == "A" && sm::initial_of("") == "?");
    api::spaces::Space s;
    s.sensitivity = "SENSITIVE";
    CHECK(sm::visibility_locked(s));
    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    return 1;
}
