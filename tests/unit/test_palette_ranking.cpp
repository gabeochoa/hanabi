#include <cstdio>
#include <string>
#include <vector>

#include "../../src/palette_rank.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

using namespace hanabi::palette;

static Row row(Kind k, std::string id, std::string title, int source,
               std::string detail = "", std::string keywords = "") {
    Row r;
    r.kind = k; r.id = id; r.title = title; r.source = source;
    r.detail = detail; r.keywords = keywords;
    return r;
}
static std::vector<std::string> ids(const std::vector<Row>& rows) {
    std::vector<std::string> out;
    for (const auto& r : rows) out.push_back(r.id);
    return out;
}
static bool has(const std::vector<Row>& rows, const std::string& id) {
    const auto all = ids(rows);
    return std::find(all.begin(), all.end(), id) != all.end();
}

int main() {
    // The score's shape: word order stops mattering, initials work, edge
    // tags drop, and a whole query at a word start beats a scattered one.
    CHECK(fuzzy_score("Toggle Sidebar", "ts").has_value());
    CHECK(fuzzy_score("[P] fix-the-thing", "fix the").has_value());
    CHECK(*fuzzy_score("harbor lights", "harbor") >
          *fuzzy_score("the harbor is far", "harbor"));
    CHECK(!fuzzy_score("sidebar", "zzz"));
    // Keywords count only when they contain the whole query, at 55%.
    Row space = row(Kind::Space, "sp", "Creator Money", 0, "", "go to space switch jump");
    CHECK(row_score(space, "switch").has_value());
    CHECK(!row_score(space, "swx"));

    std::vector<Row> rows = {
        row(Kind::Command, "cmd", "Toggle Sidebar", 0, "View"),
        row(Kind::Thread, "t1", "harbor lights audit", 1, "running"),
        row(Kind::Thread, "t2", "ledger", 2, "idle"),
        row(Kind::Child, "kid", "harbor child", 3, "Sub-agent of harbor"),
        row(Kind::Settings, "set", "Keyboard", 4, "Settings", "shortcuts"),
        row(Kind::View, "view", "Home", 5, "Sidebar"),
        row(Kind::Space, "sp2", "Harbor", 6),
        row(Kind::Tab, "tab", "open thread", 7, "running"),
    };
    Row start = row(Kind::NewSession, "new", "New conversation", -1);
    // Empty: New conversation first, threads present, no eight-row cap,
    // non-tab children out.
    const auto empty = rank(rows, "", start);
    CHECK(empty.front().id == "new");
    CHECK(has(empty, "t1"));
    CHECK(!has(empty, "kid"));
    CHECK(empty.size() == 8);
    // Six hundred threads stay six hundred rows; the window scrolls.
    std::vector<Row> many = rows;
    for (int i = 0; i < 600; ++i)
        many.push_back(row(Kind::Thread, "s" + std::to_string(i),
                           "thread " + std::to_string(i), 100 + i));
    CHECK(rank(many, "", start).size() == 608);
    CHECK(rank(many, "thread 49", start).size() > 9);

    // Typed: exact Space, strongly named sessions, Start session, then
    // the rest ranked. A loose hit never outranks starting the thing.
    Row go = row(Kind::NewSession, "start", "Start session: harbor", -1);
    const auto typed = rank(rows, "harbor", go);
    CHECK(typed[0].id == "sp2");
    CHECK(ids(typed)[1] == "t1" || ids(typed)[1] == "kid");
    CHECK(has(typed, "start"));
    // Settings answer to their raw keywords.
    CHECK(has(rank(rows, "shortcuts", go), "set"));

    // Scoped prefixes drop Start session and can really be empty.
    CHECK(rank(rows, "term:", go).empty());
    const auto chat = rank(rows, "chat: harbor", go);
    CHECK(!has(chat, "start"));
    CHECK(!chat.empty());
    CHECK(typed_link("D123456") && typed_link("t99"));
    CHECK(!typed_link("D0") && !typed_link("D123x") && !typed_link("hello"));

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
