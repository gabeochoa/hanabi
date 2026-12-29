#include <cstdio>
#include <ctime>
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
    // Home Status is Pinned, Needs you, Recents, Working, Archived. A
    // pinned archived row stays in Pinned, a snoozed blocked row parks
    // out, Needs you reads newest first with its rows gone from
    // Recents, and the running row shelves below what's live.
    CHECK(keys(b) == (std::vector<std::string>{"pinned", "needs_you", "recent", "working", "archived"}));
    CHECK(ids(find(b, "pinned")).size() == 2);
    CHECK(ids(find(b, "needs_you")) ==
          (std::vector<std::string>{"review", "blocked", "failed"}));
    CHECK(ids(find(b, "recent")) == (std::vector<std::string>{"idle"}));
    CHECK(ids(find(b, "working")) == (std::vector<std::string>{"running"}));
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
        hooks.content = [&](std::string_view id, const hanabi::sidebar_query::Query& q) {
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

    {
        // The search panel's one carve against the two it replaced. The
        // oracle below is the old panel loop verbatim in shape -- Home,
        // then Archived, deduped first-wins through a lookup -- and the
        // fixture carries every row the second carve was supposed to
        // rescue: hot and cold archived, archived pins in both halves,
        // live and archived children, automations, hidden rows, a
        // duplicate id across the halves and an id the lookup doesn't
        // know. Order matters as much as membership, because the panel
        // groups these hits without re-sorting them.
        namespace hs = hanabi::search;
        const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
        const auto make = [&](std::string id, std::string title, int i) {
            SessionSummary s = sess(std::move(id), now - (i % 9) * 86400);
            s.title = std::move(title);
            s.last_seq = i % 5;
            s.created_at = now - (30 - i % 20) * 86400;
            if (i % 4 == 0) s.space_group = "space:1";
            if (i % 4 == 1) s.space_group = "space:2";
            if (i % 3 == 0) s.web_folder = "folder:f1";
            if (i % 5 == 0) s.attached_nodes = {"laptop", "shared"};
            if (i % 5 == 1) s.attached_nodes = {"shared"};
            if (i % 6 == 0) s.origin_application = "automation";
            if (i % 6 == 1) s.origin_application = "slack";
            if (i % 7 == 0) s.state = api::ThreadState::Running;
            if (i % 7 == 1) {
                s.tag = api::ThreadTag::Blocked;
                s.state = api::ThreadState::Attention;
            }
            if (i % 7 == 2) s.tag = api::ThreadTag::Waiting;
            if (i % 13 == 0) s.hidden = true;
            if (i % 8 == 0) s.starred = true;
            s.sub_agent_count = i % 3;
            return s;
        };
        std::vector<SessionSummary> hot, kids, archive, oldKids;
        for (int i = 0; i < 48; ++i) {
            hot.push_back(make("hot-" + std::to_string(i),
                               i % 3 == 0 ? "the quota shard"
                                          : i % 3 == 1 ? "harbor lights"
                                                       : "ledger export",
                               i));
            if (i % 6 == 2) hot.back().archive_override = true;
        }
        hot.push_back(make("hot-archived-pin", "the quota shard", 8));
        hot.back().archive_override = true;
        hot.back().starred = true;
        hot.push_back(make("missing-lookup", "the quota shard", 3));
        hot.push_back(make("snoozed-live", "the quota shard", 4));
        hot.push_back(make("snoozed-archived", "the quota shard", 5));
        hot.back().archive_override = true;
        for (int i = 0; i < 20; ++i) {
            kids.push_back(make("kid-" + std::to_string(i),
                                i % 2 == 0 ? "harbor child" : "quota child",
                                50 + i));
            kids.back().parent_id = "hot-1";
            if (i % 4 == 0) kids.back().archive_override = true;
        }
        for (int i = 0; i < 90; ++i) {
            archive.push_back(make("cold-" + std::to_string(i),
                                   i % 3 == 0 ? "the quota shard"
                                              : i % 3 == 1 ? "harbor old"
                                                           : "old export",
                                   100 + i));
            archive.back().archive_override = true;
        }
        archive.push_back(make("cold-archived-pin", "the quota shard", 16));
        archive.back().archive_override = true;
        archive.back().starred = true;
        archive.push_back(make("hot-0", "harbor duplicate", 17));
        archive.back().archive_override = true;
        for (int i = 0; i < 24; ++i) {
            oldKids.push_back(make("old-kid-" + std::to_string(i),
                                   i % 2 == 0 ? "harbor child" : "quota child",
                                   220 + i));
            oldKids.back().archive_override = true;
            oldKids.back().parent_id = "hot-1";
        }

        hs::MessageIndex index;
        for (const auto* rows : {&hot, &kids, &archive, &oldKids})
            for (std::size_t i = 0; i < rows->size(); i += 2)
                index.put((*rows)[i].id,
                          {{i % 4 == 0 ? hs::LineKind::Agent : hs::LineKind::Tool,
                            "the quota shard and harbor lights https://x.test",
                            "m" + std::to_string(i)}});
        int enrichments = 0;
        SearchHooks hooks;
        hooks.revision = "index:1";
        hooks.content = [&](std::string_view id,
                            const hanabi::sidebar_query::Query& q) {
            return index.matches(id, q);
        };
        hooks.tier = [&](const std::string& id, const std::string& title,
                         const hanabi::sidebar_query::Query& q) {
            return index.tier(id, title, q);
        };
        hooks.enrich = [&](const SessionSummary& s,
                           hanabi::sidebar_query::Query::Facts& f) {
            ++enrichments;
            f.unread = s.id.size() % 2 == 0;
            if (s.space_group == "space:1") f.spaceName = "Harbor Space";
            if (s.space_group == "space:2") f.spaceName = "Ledger Space";
            if (const auto* doc = index.doc(s.id)) {
                f.hasLink = doc->has_link;
                f.hasDiff = doc->has_diff;
                f.hasCode = doc->has_code;
            } else {
                f.hasLink = false;
                f.hasDiff = false;
                f.hasCode = false;
            }
        };
        hooks.enrichProbe = [&](const api::catalog_packed::Probe& s,
                                hanabi::sidebar_query::Query::Facts& f) {
            ++enrichments;
            f.unread = s.id.size() % 2 == 0;
            if (s.space_group == "space:1") f.spaceName = "Harbor Space";
            if (s.space_group == "space:2") f.spaceName = "Ledger Space";
            if (const auto* doc = index.doc(s.id)) {
                f.hasLink = doc->has_link;
                f.hasDiff = doc->has_diff;
                f.hasCode = doc->has_code;
            } else {
                f.hasLink = false;
                f.hasDiff = false;
                f.hasCode = false;
            }
        };
        std::vector<SessionSummary> held;
        for (const auto* rows : {&hot, &kids, &archive, &oldKids})
            for (const auto& row : *rows)
                if (row.id != "missing-lookup" &&
                    std::none_of(held.begin(), held.end(), [&](const auto& h) {
                        return h.id == row.id;
                    }))
                    held.push_back(row);
        const auto lookup = [&](const std::string& id) -> const SessionSummary* {
            for (const auto& row : held)
                if (row.id == id) return &row;
            return nullptr;
        };
        int scans = 0, childScans = 0, legacyScans = 0, legacyChildScans = 0;
        const auto cold_rows = [&](int& rootScans, int& kidScans) {
            ColdRows cold;
            cold.generation = 4;
            cold.childGeneration = 7;
            cold.limit = 0;
            cold.scan = [&](const std::function<void(const SessionSummary&)>& fn) {
                ++rootScans;
                for (const auto& row : archive) fn(row);
            };
            cold.childScan =
                [&](const std::function<void(const SessionSummary&)>& fn) {
                    ++kidScans;
                    for (const auto& row : oldKids) fn(row);
                };
            return cold;
        };
        const auto legacy = [&](const std::string& q, ListOptions base) {
            std::vector<const SessionSummary*> hits;
            std::set<std::string> seen;
            for (const char* shelf : {"home", "archived"}) {
                ListOptions options = base;
                options.shelf = shelf;
                options.includeArchived = true;
                SidebarBuckets buckets;
                auto cold = cold_rows(legacyScans, legacyChildScans);
                buckets.rebuild(30, hot, q, options, hooks, {}, {}, &kids,
                                &cold);
                for (const auto& section : buckets.sections())
                    for (const auto* row : section.members)
                        if (seen.insert(row->id).second)
                            if (const auto* found = lookup(row->id))
                                hits.push_back(found);
            }
            return hits;
        };
        const auto hit_ids = [](const std::vector<const SessionSummary*>& hits) {
            std::vector<std::string> out;
            for (const auto* row : hits) out.push_back(row->id);
            return out;
        };

        const char* queries[] = {
            "the quota", "harbor", "ledger", "child", "zzq", "is:archived",
            "is:home", "in:Archived", "in:Recents", "in:Pinned",
            "is:pinned", "is:unread", "is:running", "is:needs-me",
            "is:child harbor", "is:session", "has:link", "has:children",
            "has:node", "within:7d", "within:7d harbor", "-is:archived harbor",
            "is:pinned,running", "space:1", "space:harbor", "origin:slack",
            "origin:automation", "the quota is:unread", "export -has:link",
            "machine_run_", "  harbor  ",
        };
        std::vector<ListOptions> shapes;
        for (const Grouping g : {Grouping::Space, Grouping::Folder,
                                 Grouping::Status, Grouping::Flat,
                                 Grouping::Origin, Grouping::Node}) {
            ListOptions shape;
            shape.grouping = g;
            shape.spaceKeys = {"space:1", "space:2"};
            shape.snoozed = {"snoozed-live", "snoozed-archived"};
            shape.includeSubagents = true;
            shapes.push_back(shape);
        }
        shapes.push_back(shapes[2]);
        shapes.back().includeSubagents = false;
        shapes.back().searchContent = false;
        shapes.push_back(shapes[0]);
        shapes.back().visibility.showHidden = true;
        shapes.back().visibility.showAutomation = true;
        shapes.back().onlyUngrouped = true;
        shapes.push_back(shapes[2]);
        shapes.back().sortOrder = "oldest";
        shapes.back().needsYouFirst = true;
        // The panel's own options say home/archived-included; a caller
        // that says otherwise still gets the search the function promises.
        shapes.push_back(shapes[2]);
        shapes.back().shelf = "archived";
        shapes.back().includeArchived = false;

        // The probe path against the summary path, same shapes and
        // queries: selection on packed views, hydration of the kept
        // rows only, and not one hit or page may differ.
        {
            std::vector<std::string> packedArchive, packedKids;
            for (const auto& row : archive)
                packedArchive.push_back(api::catalog_packed::pack(row));
            for (const auto& row : oldKids)
                packedKids.push_back(api::catalog_packed::pack(row));
            const auto probe_rows = [&] {
                ColdRows cold;
                cold.generation = 4;
                cold.childGeneration = 7;
                cold.scanProbes = [&](const std::function<void(
                                          const api::catalog_packed::Probe&)>& fn) {
                    for (const auto& bytes : packedArchive)
                        fn(api::catalog_packed::probe(bytes));
                };
                cold.childScanProbes =
                    [&](const std::function<void(
                            const api::catalog_packed::Probe&)>& fn) {
                        for (const auto& bytes : packedKids)
                            fn(api::catalog_packed::probe(bytes));
                    };
                cold.hydrate = [&](std::string_view id, bool child)
                    -> std::optional<SessionSummary> {
                    for (const auto& row : child ? oldKids : archive)
                        if (row.id == id) return row;
                    return std::nullopt;
                };
                return cold;
            };
            for (const auto& shape : shapes) {
                // An ordinary page first: limit, pinned prefix, totals.
                for (const char* sort : {"activity", "oldest", "newest"}) {
                    ListOptions o = shape;
                    o.shelf = "home";
                    o.sortOrder = sort;
                    int rs = 0, ks = 0;
                    auto summaryCold = cold_rows(rs, ks);
                    summaryCold.limit = 17;
                    summaryCold.pinned = {"cold-3", "cold-40"};
                    auto probeCold = probe_rows();
                    probeCold.limit = 17;
                    probeCold.pinned = {"cold-3", "cold-40"};
                    SidebarBuckets want, got;
                    want.rebuild(30, hot, "", o, hooks, {}, {}, &kids,
                                 &summaryCold);
                    got.rebuild(30, hot, "", o, hooks, {}, {}, &kids,
                                &probeCold);
                    CHECK(keys(got) == keys(want));
                    for (const auto& key : keys(want)) {
                        CHECK(ids(find(got, key)) == ids(find(want, key)));
                        CHECK(find(got, key)->size() ==
                              find(want, key)->size());
                    }
                    CHECK(got.hidden_count() == want.hidden_count());
                }
                for (const char* q : queries) {
                    int rs = 0, ks = 0;
                    auto summaryCold = cold_rows(rs, ks);
                    auto probeCold = probe_rows();
                    const auto want = search_hits(30, hot, q, shape, hooks,
                                                  &kids, &summaryCold, lookup);
                    const auto got = search_hits(30, hot, q, shape, hooks,
                                                 &kids, &probeCold, lookup);
                    if (hit_ids(got) != hit_ids(want)) {
                        std::printf("FAIL: probe search_hits('%s') has %zu "
                                    "hits, summaries have %zu\n",
                                    q, got.size(), want.size());
                        ++failures;
                    }
                }
            }
        }

        bool sawHits = false;
        for (const auto& shape : shapes)
            for (const char* q : queries) {
                auto cold = cold_rows(scans, childScans);
                const auto hits = search_hits(30, hot, q, shape, hooks, &kids,
                                              &cold, lookup);
                const auto want = legacy(q, shape);
                sawHits = sawHits || hits.size() > 20;
                if (hit_ids(hits) != hit_ids(want)) {
                    std::printf("FAIL: search_hits('%s') has %zu hits, the "
                                "two carves have %zu\n",
                                q, hits.size(), want.size());
                    ++failures;
                }
            }
        CHECK(sawHits);

        // The count typing pays. One cold scan and one child scan a query,
        // where the panel paid two of each and enriched the archive twice.
        scans = childScans = legacyScans = legacyChildScans = 0;
        enrichments = 0;
        auto cold = cold_rows(scans, childScans);
        const auto hits = search_hits(30, hot, "the quota", shapes[2], hooks,
                                      &kids, &cold, lookup);
        const int oneCarve = enrichments;
        enrichments = 0;
        const auto want = legacy("the quota", shapes[2]);
        CHECK(hit_ids(hits) == hit_ids(want));
        CHECK(scans == 1 && childScans == 1);
        CHECK(legacyScans == 2 && legacyChildScans == 2);
        // Plain text judges no facts at all now, in either shape; an
        // operator still shows the one carve enriching its hits once.
        CHECK(oneCarve == 0 && enrichments == 0);
        enrichments = 0;
        auto cold2 = cold_rows(scans, childScans);
        (void)search_hits(30, hot, "the quota is:unread", shapes[2], hooks,
                          &kids, &cold2, lookup);
        const int operatorOne = enrichments;
        enrichments = 0;
        (void)legacy("the quota is:unread", shapes[2]);
        CHECK(operatorOne > 0 && operatorOne < enrichments);
        std::printf("search_hits: %d enrichments against the two carves' %d\n",
                    oneCarve, enrichments);

        // A page limit is the one input that could break the argument --
        // a cold pin could displace a row from Home's page that Archived
        // would have kept -- so the function refuses to carry one.
        scans = childScans = 0;
        auto paged = cold_rows(scans, childScans);
        paged.limit = 5;
        paged.pinned = {"cold-3"};
        CHECK(hit_ids(search_hits(30, hot, "the quota", shapes[2], hooks,
                                  &kids, &paged, lookup)) == hit_ids(hits));
        // And no cold catalog at all is an ordinary answer, not a crash.
        CHECK(hit_ids(search_hits(30, hot, "harbor", shapes[2], hooks, &kids,
                                  nullptr, lookup))
                  .size() > 0);
    }

    {
        // Provider chats are catalog rows, and the carve owns the rest.
        // The renderer lifts their sections into the fixed band, so the
        // carve's own order only has to keep them whole and named: an
        // empty provider keeps its Home heading, and the reader's filing
        // still wins over where a chat came from.
        std::vector<SessionSummary> rows;
        rows.push_back(sess("backend", 50));
        rows.push_back(sess("cp4_muse_c1", 90));
        rows.push_back(sess("cp4_muse_c2", 80));
        rows.push_back(sess("cp4_muse_c3", 70));
        rows.back().starred = true;
        rows.push_back(sess("cp4_muse_c4", 60));
        rows.back().archive_override = true;
        rows.push_back(sess("cp5_ghost_c1", 40));
        ListOptions c;
        c.grouping = Grouping::Status;
        c.chatSections = {{"chat:muse", "Muse"}, {"chat:empty", "Quiet"}};
        SidebarBuckets got;
        got.rebuild(99, rows, "", c, kNone);
        CHECK(keys(got) == (std::vector<std::string>{"pinned", "recent",
                                                     "chat:muse", "chat:empty",
                                                     "chat:ghost", "archived"}));
        CHECK(ids(find(got, "recent")) == std::vector<std::string>{"backend"});
        CHECK(find(got, "chat:muse")->title == "Muse");
        CHECK(ids(find(got, "chat:muse")) ==
              (std::vector<std::string>{"cp4_muse_c1", "cp4_muse_c2"}));
        CHECK(ids(find(got, "pinned")) == std::vector<std::string>{"cp4_muse_c3"});
        CHECK(ids(find(got, "archived")) == std::vector<std::string>{"cp4_muse_c4"});
        CHECK(find(got, "chat:empty")->emptyNote.find("+") != std::string::npos);
        CHECK(find(got, "chat:ghost")->title == "ghost");
        CHECK(is_chat_section("chat:muse"));
        CHECK(!is_chat_section("pinned"));
        CHECK(!is_chat_section("chat:"));
        // A search doesn't need a heading for nothing, but a chat it
        // matched stays in its section among the results. The band is
        // hidden then, and this is what keeps the chat findable.
        got.rebuild(100, rows, "backend", c, kNone);
        CHECK(find(got, "chat:empty") == nullptr);
        got.rebuild(101, rows, "cp4_muse_c1", c, kNone);
        CHECK(ids(find(got, "chat:muse")) ==
              std::vector<std::string>{"cp4_muse_c1"});
        // The sections are part of the memo key.
        ListOptions other = c;
        other.chatSections.clear();
        CHECK(!(other == c));
    }

    {
        // A provider band opens with its main chat, then reads newest
        // first. The import stamps side chats newer than the main one
        // all the time, and neither the sidebar's sort choice nor
        // needs-you-first may bury it again.
        std::vector<SessionSummary> rows;
        rows.push_back(sess("cp4_muse_muse-main", 10));
        rows.back().title = "Main chat";
        rows.push_back(sess("cp4_muse_c1", 90));
        rows.push_back(sess("cp4_muse_c2", 80));
        rows.back().tag = api::ThreadTag::Blocked;
        rows.back().state = api::ThreadState::Attention;
        // A side chat wearing the name can't demote the row the
        // importer actually wrote as muse-main, and a tie on the
        // clock settles on the id rather than on catalog order.
        rows.push_back(sess("cp4_muse_c3", 95));
        rows.back().title = "Main chat";
        rows.push_back(sess("cp4_muse_c5", 70));
        rows.push_back(sess("cp4_muse_c4", 70));
        for (auto& row : rows) row.created_at = 200 - row.updated_at;
        ListOptions c;
        c.grouping = Grouping::Status;
        c.sortOrder = "oldest";
        c.needsYouFirst = true;
        c.chatSections = {{"chat:muse", "Muse"}};
        SidebarBuckets got;
        got.rebuild(120, rows, "", c, kNone);
        CHECK(ids(find(got, "chat:muse")) ==
              (std::vector<std::string>{"cp4_muse_muse-main", "cp4_muse_c3",
                                        "cp4_muse_c1", "cp4_muse_c2",
                                        "cp4_muse_c4", "cp4_muse_c5"}));

        // A drag orders everything under the main chat. The renderer
        // lifts the main chat back after the hand-arranged prefix, so
        // the reader's arrangement of the rest survives exactly.
        std::vector<const SessionSummary*> members =
            find(got, "chat:muse")->members;
        apply_row_order(members, {"cp4_muse_c2", "cp4_muse_c5",
                                  "cp4_muse_muse-main"});
        lift_main_chat(members);
        std::vector<std::string> dragged;
        for (const auto* row : members) dragged.push_back(row->id);
        CHECK(dragged == (std::vector<std::string>{
                             "cp4_muse_muse-main", "cp4_muse_c2",
                             "cp4_muse_c5", "cp4_muse_c3", "cp4_muse_c1",
                             "cp4_muse_c4"}));

        // Without the importer's id, the chat titled "Main chat"
        // stands in; without either, the section is simply newest
        // first.
        std::vector<SessionSummary> titled;
        titled.push_back(sess("cp6_hosted_old", 5));
        titled.back().title = "Main chat";
        titled.push_back(sess("cp6_hosted_new", 50));
        std::vector<const SessionSummary*> order{&titled[1], &titled[0]};
        sort_chat_rows(order);
        CHECK(order[0]->id == "cp6_hosted_old");
        titled[0].title = "An old chat";
        sort_chat_rows(order);
        CHECK(order[0]->id == "cp6_hosted_new");
    }


    {
        // Settlement: the rules first, then where the carve files their
        // answers. The clock is a fixture, which is the point -- the
        // automatic half is derived from it, so a test can stand on
        // either side of the line without waiting a week.
        namespace st = hanabi::settlement;
        const std::int64_t day = st::kDaySeconds;
        const std::int64_t now = 100 * day;
        st::Rules idle;
        idle.idle = true;
        st::Facts quiet;
        quiet.activity = {now - 7 * day, 12};
        CHECK(st::verdict(quiet, {}, idle, now) == (st::Verdict{true, st::Reason::Idle}));
        quiet.activity.at += 1;
        CHECK(!st::verdict(quiet, {}, idle, now).settled);
        quiet.activity.at = now - 30 * day;
        // Off means off, and an unknown stamp is never ancient.
        CHECK(!st::verdict(quiet, {}, st::Rules{}, now).settled);
        st::Facts unknown;
        CHECK(!st::verdict(unknown, {}, idle, now).settled);
        // Days clamp rather than wrapping a hand-edited file into a
        // rule nobody chose.
        CHECK(st::clamped_days(0) == 1);
        CHECK(st::clamped_days(500) == 90);

        // Everything that blocks the automatic rules blocks them alone.
        for (auto block : {&st::Facts::pinned, &st::Facts::snoozed,
                           &st::Facts::active_work,
                           &st::Facts::pending_question,
                           &st::Facts::background_work, &st::Facts::frozen}) {
            st::Facts f = quiet;
            f.*block = true;
            CHECK(!st::verdict(f, {}, idle, now).settled);
        }
        st::Record opted = st::with_auto_opt_out({}, true);
        CHECK(!st::verdict(quiet, opted, idle, now).settled);

        // By hand, then new activity. The sequence counts where a
        // backend keeps one, so a message inside the same second
        // still brings the thread back.
        st::Facts fresh;
        fresh.activity = {now - 60, 12};
        st::Record mine = st::settled_by_hand(opted, fresh.activity, now);
        CHECK(mine.auto_opt_out);  // settling by hand doesn't opt it back in
        CHECK(st::verdict(fresh, mine, idle, now) ==
              (st::Verdict{true, st::Reason::Manual}));
        fresh.activity.seq = 13;
        CHECK(!st::verdict(fresh, mine, idle, now).settled);
        fresh.activity = {now - 30, 12};
        CHECK(!st::verdict(fresh, mine, idle, now).settled);
        // Archive wins the section without erasing the record.
        fresh.activity = {now - 60, 12};
        fresh.archived = true;
        CHECK(!st::verdict(fresh, mine, idle, now).settled);
        fresh.archived = false;
        CHECK(st::verdict(fresh, mine, idle, now).settled);

        // Un-settling an idle thread sticks for that stretch of quiet
        // and no longer: the next message starts a new one.
        st::Record kept = st::kept_active({}, quiet.activity);
        CHECK(!st::verdict(quiet, kept, idle, now).settled);
        quiet.activity = {now - 10 * day, 13};
        CHECK(!st::verdict(quiet, kept, idle, now - 4 * day).settled);
        CHECK(st::verdict(quiet, kept, idle, now).settled);

        // The linked-change rules, which no backend feeds yet. They're
        // asserted here so the shape a backend has to report is a
        // tested one rather than a hope.
        st::Rules linked = idle;
        linked.linked_change = true;
        st::Facts merged;
        merged.activity = {now - 60, 1};
        merged.linked = st::LinkedChange{st::LinkedState::Merged};
        CHECK(st::verdict(merged, {}, linked, now) ==
              (st::Verdict{true, st::Reason::LinkedChange}));
        merged.linked = st::LinkedChange{st::LinkedState::Closed};
        CHECK(st::verdict(merged, {}, linked, now).settled);
        merged.pending_question = true;
        CHECK(!st::verdict(merged, {}, linked, now).settled);
        st::Facts open = quiet;
        open.linked = st::LinkedChange{st::LinkedState::Open};
        CHECK(st::verdict(open, {}, linked, now).settled);
        linked.keep_with_linked_change = true;
        CHECK(!st::verdict(open, {}, linked, now).settled);
        // Keeping a thread that has a change doesn't keep one whose
        // change merged.
        open.linked = st::LinkedChange{st::LinkedState::Merged};
        CHECK(st::verdict(open, {}, linked, now).reason == st::Reason::LinkedChange);

        // Now the carve. Settled stands below the live list and above
        // Archived, its rows leave Needs you, and it outranks a pin
        // because only the reader can settle one.
        std::vector<SessionSummary> rows;
        rows.push_back(sess("live", now - 60));
        rows.push_back(sess("idle-old", now - 9 * day));
        rows.back().tag = api::ThreadTag::Blocked;
        rows.back().state = api::ThreadState::Attention;
        rows.push_back(sess("exempt", now - 9 * day));
        rows.push_back(sess("asking-old", now - 9 * day));
        rows.back().asking = true;
        rows.push_back(sess("running-old", now - 9 * day));
        rows.back().state = api::ThreadState::Running;
        rows.push_back(sess("pinned-done", now - 60));
        rows.back().starred = true;
        rows.push_back(sess("archived", now - 60));
        rows.back().archive_override = true;
        ListOptions o;
        o.grouping = Grouping::Status;
        o.settlement.rules = idle;
        o.settlement.now = now;
        o.settlement.records["exempt"] = st::with_auto_opt_out({}, true);
        o.settlement.records["pinned-done"] =
            st::settled_by_hand({}, {now - 60, 0}, now);
        SidebarBuckets got;
        got.rebuild(200, rows, "", o, kNone);
        CHECK(keys(got) == (std::vector<std::string>{"needs_you", "recent",
                                                     "working", "settled",
                                                     "archived"}));
        CHECK(ids(find(got, "settled")) ==
              (std::vector<std::string>{"pinned-done", "idle-old"}));
        CHECK(ids(find(got, "needs_you")) ==
              std::vector<std::string>{"asking-old"});
        CHECK(ids(find(got, "recent")).size() == 2);
        CHECK(ids(find(got, "working")) ==
              (std::vector<std::string>{"running-old"}));
        // The badges agree with the panels: settled blocked work
        // doesn't count, asking work still does.
        CHECK(panel_counts(rows, VisibilityRules{}, {}, o.settlement).blocked == 1);
        ListOptions blocked = o;
        blocked.shelf = "blocked";
        got.rebuild(201, rows, "", blocked, kNone);
        CHECK(got.sections().size() == 1);
        CHECK(ids(&got.sections()[0]) == std::vector<std::string>{"asking-old"});
        // A search still finds a settled thread, in its own section.
        got.rebuild(202, rows, "idle-old", o, kNone);
        CHECK(ids(find(got, "settled")) == std::vector<std::string>{"idle-old"});
        // Turning the rule off gives the rule's threads back and keeps
        // the reader's own filing. The inputs are part of the memo
        // key, so the same revision rebuilds when they move.
        ListOptions off = o;
        off.settlement.rules.idle = false;
        CHECK(!(off == o));
        got.rebuild(202, rows, "", off, kNone);
        CHECK(ids(find(got, "settled")) ==
              std::vector<std::string>{"pinned-done"});
        // New activity on the manually settled pin brings it back to
        // Pinned, with no record clearing anywhere.
        rows[5].updated_at = now - 10;
        got.rebuild(203, rows, "", off, kNone);
        CHECK(find(got, "settled") == nullptr);
        CHECK(ids(find(got, "pinned")) ==
              std::vector<std::string>{"pinned-done"});
    }

    {
        // The Working shelf, and everything that outranks it. Home's
        // filing comes first -- a pin, a snooze, settlement, archive
        // and a provider chat all keep their own sections even while
        // they run -- and anything that wants the reader stays above
        // the shelf. What's left running shelves together: a live run,
        // working testimony with no run behind it, and parents waiting
        // on helpers.
        std::vector<SessionSummary> rows;
        rows.push_back(sess("pinned-running", 100));
        rows.back().starred = true;
        rows.back().state = api::ThreadState::Running;
        rows.push_back(sess("asking-running", 99));
        rows.back().asking = true;
        rows.back().state = api::ThreadState::Running;
        rows.push_back(sess("review-running", 98));
        rows.back().state = api::ThreadState::Running;
        rows.back().tag = api::ThreadTag::Review;
        rows.push_back(sess("frozen-running", 97));
        rows.back().frozen = true;
        rows.back().state = api::ThreadState::Running;
        rows.push_back(sess("idle", 90));
        rows.push_back(sess("running", 96));
        rows.back().state = api::ThreadState::Running;
        rows.push_back(sess("testimony", 95));
        rows.back().state = api::ThreadState::Working;
        rows.push_back(sess("waiting-helpers", 94));
        rows.back().state = api::ThreadState::Parked;
        rows.back().sub_agent_running_count = 2;
        rows.push_back(sess("waiting-descendants", 93));
        rows.back().working_descendants = 1;
        rows.push_back(sess("settled-running", 92));
        rows.back().state = api::ThreadState::Running;
        rows.push_back(sess("snoozed-running", 91));
        rows.back().state = api::ThreadState::Running;
        rows.push_back(sess("archived-running", 89));
        rows.back().state = api::ThreadState::Running;
        rows.back().archive_override = true;
        rows.push_back(sess("cp4_muse_c9", 88));
        rows.back().state = api::ThreadState::Running;
        ListOptions o;
        o.grouping = Grouping::Status;
        o.snoozed = {"snoozed-running"};
        o.settlement.now = 200;
        o.settlement.records["settled-running"] =
            hanabi::settlement::settled_by_hand({}, {92, 0}, 200);
        o.chatSections = {{"chat:muse", "Muse"}};
        SidebarBuckets got;
        got.rebuild(300, rows, "", o, kNone);
        CHECK(keys(got) == (std::vector<std::string>{
                               "pinned", "needs_you", "recent", "working",
                               "chat:muse", "settled", "archived"}));
        CHECK(ids(find(got, "pinned")) ==
              (std::vector<std::string>{"pinned-running"}));
        CHECK(ids(find(got, "needs_you")) ==
              (std::vector<std::string>{"asking-running", "review-running"}));
        // Frozen isn't making progress, so it stays with the live rows.
        CHECK(ids(find(got, "recent")) ==
              (std::vector<std::string>{"frozen-running", "idle"}));
        CHECK(ids(find(got, "working")) ==
              (std::vector<std::string>{"running", "testimony",
                                        "waiting-helpers",
                                        "waiting-descendants"}));
        CHECK(ids(find(got, "settled")) ==
              (std::vector<std::string>{"settled-running"}));
        CHECK(find(got, "working")->size() == 4);

        // Finishing is activity, and the shelf is derived, so the next
        // list simply doesn't find the thread working any more. Its
        // new stamp stands it at the top of Recents -- nobody stored a
        // position to restore. Failing and asking land it in Needs
        // you instead, which is where a thread that wants the reader
        // belonged all along.
        auto row = [&](const char* id) {
            for (auto& s : rows)
                if (s.id == id) return &s;
            return &rows[0];
        };
        row("running")->state = api::ThreadState::Parked;
        row("running")->updated_at = 120;
        got.rebuild(301, rows, "", o, kNone);
        CHECK(ids(find(got, "recent")).front() == "running");
        CHECK(find(got, "working")->size() == 3);
        row("testimony")->state = api::ThreadState::Attention;
        row("testimony")->tag = api::ThreadTag::Failed;
        row("testimony")->updated_at = 121;
        got.rebuild(302, rows, "", o, kNone);
        CHECK(ids(find(got, "needs_you")).front() == "testimony");
        row("waiting-helpers")->asking = true;
        row("waiting-helpers")->updated_at = 122;
        got.rebuild(303, rows, "", o, kNone);
        CHECK(ids(find(got, "needs_you")).front() == "waiting-helpers");
        CHECK(ids(find(got, "working")) ==
              (std::vector<std::string>{"waiting-descendants"}));

        // Off puts every thread back in its group, at the same catalog
        // revision: the switch is part of the memo key.
        ListOptions off = o;
        off.workingSection = false;
        CHECK(!(off == o));
        CHECK(got.rebuild(303, rows, "", off, kNone));
        CHECK(find(got, "working") == nullptr);
        CHECK(ids(find(got, "recent")).size() == 4);

        // A search ranks what matched rather than demoting a running
        // hit, and the panels away from Home keep their own shapes.
        got.rebuild(304, rows, "waiting-descendants", o, kNone);
        CHECK(find(got, "working") == nullptr);
        CHECK(ids(find(got, "recent")) ==
              (std::vector<std::string>{"waiting-descendants"}));
        ListOptions custom = o;
        custom.shelf = "custom";
        got.rebuild(305, rows, "", custom, kNone);
        CHECK(find(got, "working") == nullptr);
        CHECK(find(got, "status:working") != nullptr);

        // Filing groupings keep their rows. A Space that lost its
        // running threads to a shelf would answer for less than it
        // holds, so the shelf stands only under the live list that
        // Status draws. Flat asked for no grouping at all.
        std::vector<SessionSummary> spaced;
        spaced.push_back(sess("personal-idle", 50));
        spaced.push_back(sess("space-running", 60));
        spaced.back().space_group = "space:1";
        spaced.back().state = api::ThreadState::Running;
        ListOptions space;
        space.grouping = Grouping::Space;
        space.spaceKeys = {"space:1"};
        got.rebuild(306, spaced, "", space, kNone);
        CHECK(find(got, "working") == nullptr);
        CHECK(ids(find(got, "space:1")) ==
              (std::vector<std::string>{"space-running"}));
        ListOptions spacesPanel = space;
        spacesPanel.shelf = "spaces";
        spacesPanel.grouping = Grouping::Status;
        got.rebuild(306, spaced, "", spacesPanel, kNone);
        CHECK(find(got, "working") == nullptr);
        ListOptions flat;
        flat.grouping = Grouping::Flat;
        got.rebuild(307, spaced, "", flat, kNone);
        CHECK(keys(got) == (std::vector<std::string>{"threads"}));

        // A chosen sort still governs the shelf. Activity is what
        // brings a finished thread back on top; oldest-created says
        // the clock shouldn't move rows, and the shelf believes it.
        std::vector<SessionSummary> datedRows;
        datedRows.push_back(sess("newer-run", 100));
        datedRows.back().created_at = 300;
        datedRows.back().state = api::ThreadState::Running;
        datedRows.push_back(sess("older-run", 90));
        datedRows.back().created_at = 100;
        datedRows.back().state = api::ThreadState::Running;
        ListOptions oldest;
        oldest.grouping = Grouping::Status;
        oldest.sortOrder = "oldest";
        got.rebuild(308, datedRows, "", oldest, kNone);
        CHECK(ids(find(got, "working")) ==
              (std::vector<std::string>{"older-run", "newer-run"}));
    }

    std::printf("test_sidebar_buckets: %d failures\n", failures);
    return failures ? 1 : 0;
}
