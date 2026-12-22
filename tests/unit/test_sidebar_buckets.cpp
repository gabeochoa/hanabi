#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ecs/sidebar_buckets.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

using namespace ecs::model;
using api::SessionSummary;

static SessionSummary sess(std::string id, std::int64_t at = 100) {
    SessionSummary s;
    s.id = id;
    s.title = "thread " + id;
    s.updated_at = at;
    return s;
}
static const ListSection* find(const SidebarBuckets& b, const std::string& key) {
    for (const auto& s : b.sections())
        if (s.key == key) return &s;
    return nullptr;
}
static std::vector<std::string> ids(const ListSection* s) {
    std::vector<std::string> out;
    if (s)
        for (const auto* m : s->members) out.push_back(m->id);
    return out;
}
static std::vector<std::string> keys(const SidebarBuckets& b) {
    std::vector<std::string> out;
    for (const auto& s : b.sections()) out.push_back(s.key);
    return out;
}
static const SearchHooks kNone;

static std::vector<SessionSummary> catalog() {
    std::vector<SessionSummary> v;
    v.push_back(sess("pin-old", 10));
    v.back().starred = true;
    v.push_back(sess("pin-archived", 20));
    v.back().starred = true;
    v.back().archive_override = true;
    v.push_back(sess("blocked", 90));
    v.back().tag = api::ThreadTag::Blocked;
    v.back().state = api::ThreadState::Attention;
    v.push_back(sess("failed", 80));
    v.back().tag = api::ThreadTag::Failed;
    v.push_back(sess("review", 95));
    v.back().tag = api::ThreadTag::Waiting;
    v.push_back(sess("running", 99));
    v.back().state = api::ThreadState::Running;
    v.push_back(sess("idle", 70));
    v.push_back(sess("archived", 60));
    v.back().archive_override = true;
    v.push_back(sess("snoozed", 98));
    v.back().tag = api::ThreadTag::Blocked;
    return v;
}

int main() {
    auto sessions = catalog();
    ListOptions o;
    o.grouping = Grouping::Status;
    o.snoozed = {"snoozed"};
    SidebarBuckets b;
    b.rebuild(1, sessions, "", o, kNone);
    // Home Status is Pinned, Needs you, Recents, Archived. A pinned
    // archived row stays in Pinned, a snoozed blocked row parks out, and
    // Needs you reads newest first with its rows gone from Recents.
    CHECK(keys(b) == (std::vector<std::string>{"pinned", "needs_you", "recent", "archived"}));
    CHECK(ids(find(b, "pinned")).size() == 2);
    CHECK(ids(find(b, "needs_you")) ==
          (std::vector<std::string>{"review", "blocked", "failed"}));
    CHECK(ids(find(b, "recent")) == (std::vector<std::string>{"running", "idle"}));
    CHECK(ids(find(b, "archived")) == (std::vector<std::string>{"archived"}));
    CHECK(find(b, "archived")->page == 50);
    // The memo: same revision and options keep the answer.
    CHECK(!b.rebuild(1, sessions, "", o, kNone));
    CHECK(b.rebuild(1, sessions, "thread", o, kNone));  // unversioned hooks rebuild a query
    CHECK(find(b, "needs_you") == nullptr);              // and Needs you doesn't draw

    // Panels carve. Blocked holds blocked and failed, never archived or
    // snoozed; Snoozed holds the parked row; Archived excludes pins.
    o.shelf = "blocked";
    b.rebuild(2, sessions, "", o, kNone);
    CHECK(b.total_rows() == 2);
    o.shelf = "snoozed";
    b.rebuild(2, sessions, "", o, kNone);
    CHECK(ids(find(b, "snoozed")) == (std::vector<std::string>{"snoozed"}));
    o.shelf = "archived";
    b.rebuild(2, sessions, "", o, kNone);
    CHECK(ids(find(b, "archived")) == (std::vector<std::string>{"archived"}));
    o.shelf = "review";
    b.rebuild(2, sessions, "", o, kNone);
    CHECK(b.total_rows() == 1);  // waiting testimony maps to review

    // Status away from Home: waiting longest first, then working, finished.
    o.shelf = "custom";
    b.rebuild(2, sessions, "", o, kNone);
    CHECK(find(b, "status:waiting") != nullptr);
    CHECK(ids(find(b, "status:waiting")).front() == "failed");
    CHECK(ids(find(b, "status:working")) == (std::vector<std::string>{"running"}));

    // Hidden layers and automations.
    std::vector<SessionSummary> hidden;
    hidden.push_back(sess("explicit"));
    hidden.back().hidden = true;
    hidden.back().starred = true;  // a pin doesn't rescue explicit hidden
    hidden.push_back(sess("titled"));
    hidden.back().title = "hide-this-session-secret";
    hidden.push_back(sess("auto"));
    hidden.back().title = "machine_run_0123456789abcdef0123456789abcdef";
    hidden.push_back(sess("auto-pinned"));
    hidden.back().origin_application = "automation";
    hidden.back().starred = true;
    hidden.push_back(sess("plain"));
    o = ListOptions{};
    o.grouping = Grouping::Status;
    b.rebuild(3, hidden, "", o, kNone);
    CHECK(b.total_rows() == 2);
    CHECK(b.automation_count() == 1);
    CHECK(b.hidden_count() == 2);
    o.shelf = "automations";
    b.rebuild(3, hidden, "", o, kNone);
    CHECK(b.total_rows() == 2);  // roots, not explicitly hidden, pins included
    o.shelf = "home";
    b.rebuild(3, hidden, "origin:automation", o, kNone);
    CHECK(b.total_rows() >= 1);  // asking by name lifts the layer
    VisibilityRules bad;
    bad.hidePattern = "[";
    CHECK(!title_is_hidden("anything", bad.hidePattern));  // invalid hides nothing
    CHECK(title_is_hidden("scheduler-1", "^(scheduler-|machine_)"));
    CHECK(!title_is_hidden("plain", "^(scheduler-|machine_)"));
    CHECK(!title_is_hidden("scheduler-1", "^other-"));  // pattern change drops verdicts
    CHECK(title_is_hidden("other-1", "^other-"));
    CHECK(display_title_without_hide_prefix("hide-this-session-x") == "x");

    // Groupings: Space keeps empty Spaces and Personal, Node is total over
    // attachments, Origin sorts its terms, only-ungrouped means something
    // under all three.
    std::vector<SessionSummary> grouped;
    grouped.push_back(sess("a", 30));
    grouped.back().space_group = "space:1";
    grouped.back().attached_nodes = {"shared-mac", "laptop"};
    grouped.back().origin_application = "slack";
    grouped.push_back(sess("b", 20));
    grouped.push_back(sess("c", 10));
    grouped.back().web_folder = "folder:f1";
    o = ListOptions{};
    o.grouping = Grouping::Space;
    o.spaceKeys = {"space:1", "space:2"};
    b.rebuild(4, grouped, "", o, kNone);
    CHECK(keys(b) == (std::vector<std::string>{"personal", "space:1", "space:2"}));
    CHECK(find(b, "space:2")->members.empty());
    o.grouping = Grouping::Node;
    b.rebuild(4, grouped, "", o, kNone);
    CHECK(ids(find(b, "node:laptop")).size() == 1);
    CHECK(ids(find(b, "node:shared-mac")).size() == 1);
    CHECK(ids(find(b, "node:")).size() == 2);
    o.onlyUngrouped = true;
    b.rebuild(4, grouped, "", o, kNone);
    CHECK(b.total_rows() == 2);
    o.onlyUngrouped = false;
    o.grouping = Grouping::Folder;
    o.folderKeys = {"folder:f1", "folder:empty"};
    b.rebuild(4, grouped, "", o, kNone);
    CHECK(find(b, "folder:f1") != nullptr);
    CHECK(find(b, "ungrouped") != nullptr);
    o.grouping = Grouping::Origin;
    b.rebuild(4, grouped, "", o, kNone);
    CHECK(find(b, "origin:slack") != nullptr);
    CHECK(find(b, "origin:web") != nullptr);
    o.grouping = Grouping::Flat;
    b.rebuild(4, grouped, "", o, kNone);
    CHECK(b.sections().size() == 1 && b.sections()[0].headerless);

    // Sorts apply to every bucket, and newest-created reverses oldest whole.
    std::vector<SessionSummary> dated;
    dated.push_back(sess("new", 10));
    dated.back().created_at = 300;
    dated.push_back(sess("old", 99));
    dated.back().created_at = 100;
    dated.push_back(sess("unknown", 50));
    o = ListOptions{};
    o.grouping = Grouping::Status;
    o.sortOrder = "oldest";
    b.rebuild(5, dated, "", o, kNone);
    CHECK(ids(find(b, "recent")) == (std::vector<std::string>{"old", "new", "unknown"}));
    o.sortOrder = "newest";
    b.rebuild(5, dated, "", o, kNone);
    CHECK(ids(find(b, "recent")) == (std::vector<std::string>{"unknown", "new", "old"}));

    // A real catalog shape: 500 recent rows stay one section with no cap.
    std::vector<SessionSummary> big;
    for (int i = 0; i < 500; ++i) big.push_back(sess("s" + std::to_string(i), i));
    o = ListOptions{};
    o.grouping = Grouping::Status;
    b.rebuild(6, big, "", o, kNone);
    CHECK(find(b, "recent")->members.size() == 500);
    CHECK(find(b, "recent")->page == 0);

    // Badges count what the panels show.
    const auto counts = panel_counts(sessions, VisibilityRules{}, {"snoozed"});
    CHECK(counts.blocked == 2 && counts.review == 1 && counts.home == 3);

    // Search, through the buckets with a NON-DAY operator -- the test whose
    // absence let "is:needs-me returns zero rows unless last_active: rides
    // along" survive. Operators alone, operators with words, content hits
    // ranked inside their bucket, N of M, children, and archived.
    {
        namespace hs = hanabi::search;
        hs::MessageIndex index;
        index.put("idle", {{hs::LineKind::Agent, "the harbor lights are on", "m1"}});
        index.put("running", {{hs::LineKind::Tool, "grep lights then harbor", "m2"}});
        SearchHooks hooks;
        hooks.content = [&](const std::string& id, const hanabi::sidebar_query::Query& q) {
            return index.matches(id, q);
        };
        hooks.tier = [&](const std::string& id, const std::string& title,
                         const hanabi::sidebar_query::Query& q) {
            return index.tier(id, title, q);
        };
        o = ListOptions{};
        o.grouping = Grouping::Status;
        o.snoozed = {"snoozed"};
        b.rebuild(7, sessions, "is:needs-me", o, hooks);
        CHECK(b.total_rows() == 3);  // blocked, failed, review; no day token
        b.rebuild(7, sessions, "is:running", o, hooks);
        CHECK(b.total_rows() == 1);
        b.rebuild(7, sessions, "has:link", o, hooks);
        CHECK(b.parsed_query().ignored.empty());
        b.rebuild(7, sessions, "harbor lights", o, hooks);
        // The body phrase (idle, older) outranks the newer tool hit, and
        // the section remembers what it held before the query.
        CHECK(ids(find(b, "recent")) == (std::vector<std::string>{"idle", "running"}));
        CHECK(find(b, "recent")->totalBeforeQuery == 5);
        CHECK(find(b, "pinned") != nullptr);  // titled, zero hits, still a header
        CHECK(find(b, "pinned")->members.empty());
        // Titles-only mode never asks the index.
        o.searchContent = false;
        b.rebuild(7, sessions, "harbor", o, hooks);
        CHECK(b.total_rows() == 0);
        o.searchContent = true;
        // Archived hits are real, and Include archived off drops them.
        b.rebuild(7, sessions, "is:archived", o, hooks);
        CHECK(b.total_rows() == 1);
        o.includeArchived = false;
        b.rebuild(7, sessions, "is:archived", o, hooks);
        CHECK(b.total_rows() == 0);
        o.includeArchived = true;
        // A plain child request widens the pool past Include sub-agents.
        std::vector<SessionSummary> kids;
        kids.push_back(sess("kid", 96));
        kids.back().parent_id = "idle";
        kids.back().title = "harbor child";
        b.rebuild(7, sessions, "is:child harbor", o, hooks, {}, {}, &kids);
        CHECK(b.total_rows() == 1);
        b.rebuild(7, sessions, "harbor", o, hooks, {}, {}, &kids);
        CHECK(b.total_rows() == 2);  // children stay out unasked
        o.includeSubagents = true;
        b.rebuild(7, sessions, "harbor", o, hooks, {}, {}, &kids);
        CHECK(b.total_rows() == 3);
        // 500 rows under a live query: every hit admitted, no cap here.
        o = ListOptions{};
        o.grouping = Grouping::Status;
        b.rebuild(8, big, "thread", o, hooks);
        CHECK(b.total_rows() == 500);
        b.rebuild(8, big, "is:session", o, hooks);
        CHECK(b.total_rows() == 500);
        // A versioned query keeps its carve until what it read moves.
        hooks.revision = "index:1";
        CHECK(b.rebuild(8, big, "thread", o, hooks));
        CHECK(!b.rebuild(8, big, "thread", o, hooks));
        hooks.revision = "index:2";
        CHECK(b.rebuild(8, big, "thread", o, hooks));
        CHECK(b.rebuild(8, big, "other", o, hooks));
    }

    {
        // The archive on disk: a page hydrates, the header still counts
        // the whole shelf, a hand-arranged row past the page rides along,
        // and a search finds every match with its before-query total.
        std::vector<SessionSummary> archive;
        for (int i = 0; i < 300; ++i) {
            archive.push_back(sess("cold-" + std::to_string(i), i));
            archive.back().archive_override = true;
            archive.back().title = i % 10 == 0 ? "harbor old" : "old thread";
        }
        int scans = 0;
        ColdRows cold;
        cold.generation = 4;
        cold.limit = 50;
        cold.pinned = {"cold-3"};
        cold.scan = [&](const std::function<void(const SessionSummary&)>& fn) {
            ++scans;
            for (const auto& row : archive) fn(row);
        };
        o = ListOptions{};
        o.grouping = Grouping::Status;
        std::vector<SessionSummary> hot{sess("live", 500)};
        b.rebuild(20, hot, "", o, kNone, {}, {}, nullptr, &cold);
        CHECK(find(b, "archived") != nullptr);
        CHECK(find(b, "archived")->size() == 300);
        CHECK(find(b, "archived")->members.size() == 51);
        CHECK(find(b, "archived")->members.front()->id == "cold-299");
        // A hot delta doesn't rescan history.
        b.rebuild(21, hot, "", o, kNone, {}, {}, nullptr, &cold);
        CHECK(scans == 1);
        cold.limit = 0;
        cold.pinned.clear();
        b.rebuild(21, hot, "harbor", o, kNone, {}, {}, nullptr, &cold);
        CHECK(find(b, "archived")->members.size() == 30);
        CHECK(find(b, "archived")->totalBeforeQuery == 300);
        o.shelf = "archived";
        cold.limit = 50;
        b.rebuild(21, hot, "", o, kNone, {}, {}, nullptr, &cold);
        CHECK(find(b, "archived")->size() == 300);

        // Archived children join only a search that asked for children,
        // and they land in Archived with the count beside them. An
        // ordinary list doesn't scan them at all.
        std::vector<SessionSummary> oldKids;
        for (int i = 0; i < 20; ++i) {
            oldKids.push_back(sess("kid-" + std::to_string(i), 400 + i));
            oldKids.back().archive_override = true;
            oldKids.back().parent_id = "live";
            oldKids.back().title = i % 2 == 0 ? "harbor child" : "old child";
        }
        int childScans = 0;
        cold.childGeneration = 7;
        cold.childScan = [&](const std::function<void(const SessionSummary&)>& fn) {
            ++childScans;
            for (const auto& row : oldKids) fn(row);
        };
        std::vector<SessionSummary> noKids;
        o = ListOptions{};
        o.grouping = Grouping::Status;
        cold.limit = 0;
        b.rebuild(22, hot, "harbor", o, kNone, {}, {}, &noKids, &cold);
        CHECK(childScans == 0);
        CHECK(find(b, "archived")->members.size() == 30);
        o.includeSubagents = true;
        b.rebuild(22, hot, "harbor", o, kNone, {}, {}, &noKids, &cold);
        CHECK(childScans == 1);
        CHECK(find(b, "archived")->members.size() == 40);
        CHECK(find(b, "archived")->totalBeforeQuery == 320);
    }

    std::printf("test_sidebar_buckets: %d failures\n", failures);
    return failures ? 1 : 0;
}
