#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "../../src/core/palette_rank.h"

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

// The ranking as it stood before the corpus cache, kept as an oracle.
// The cache changed where folded fields live and how a walk scores its
// hits, and neither was allowed to change an order or a score; only a
// second implementation can say that, because rank() now routes through
// the prepared path and would happily agree with itself.
namespace oracle {
inline std::optional<double> fuzzy(std::string_view title_raw,
                                   std::string_view query_raw) {
    const std::string title = folded(title_raw);
    const std::string query = folded(query_raw);
    if (query.empty()) return 0.0;
    if (title.empty()) return std::nullopt;
    const auto walk = [&](bool prefer_word_starts) {
        std::vector<std::size_t> hits;
        std::size_t at = 0;
        for (const char c : query) {
            if (c == ' ') continue;
            std::size_t found = std::string::npos;
            for (std::size_t i = at; i < title.size(); ++i)
                if (title[i] == c) {
                    if (found == std::string::npos) found = i;
                    if (!prefer_word_starts) break;
                    if (word_start(title, i)) { found = i; break; }
                    if (i > found + 12) break;
                }
            if (found == std::string::npos) return std::vector<std::size_t>{};
            hits.push_back(found);
            at = found + 1;
        }
        return hits;
    };
    std::optional<double> best;
    for (const bool prefer : {true, false}) {
        const auto hits = walk(prefer);
        if (hits.empty()) continue;
        double score = 10.0 * static_cast<double>(hits.size());
        if (hits[0] == 0) score += 30;
        int streak = 0;
        for (std::size_t i = 0; i < hits.size(); ++i) {
            if (word_start(title, hits[i])) score += 20;
            if (i > 0) {
                if (hits[i] == hits[i - 1] + 1) {
                    ++streak;
                    score += 5.0 * std::min(streak, 4);
                } else {
                    streak = 0;
                    score -= static_cast<double>(hits[i] - hits[i - 1] - 1);
                }
            }
        }
        if (const std::size_t whole = title.find(query); whole != std::string::npos)
            score += word_start(title, whole) ? 45 : 15;
        score -= static_cast<double>(title.size()) / 10.0;
        if (!best || score > *best) best = score;
    }
    return best;
}
inline std::optional<double> score(const Row& row, std::string_view query) {
    std::optional<double> best = fuzzy(row.title, query);
    const std::string q = folded(query);
    for (const std::string* extra : {&row.keywords, &row.detail}) {
        if (extra->empty() || folded(*extra).find(q) == std::string::npos)
            continue;
        const auto s = fuzzy(*extra, query);
        if (s) {
            const double weighted = *s * 0.55;
            if (!best || weighted > *best) best = weighted;
        }
    }
    if (!best) return std::nullopt;
    return *best + kind_bias(row.kind);
}
inline bool strong(std::string_view title_raw, std::string_view query_raw) {
    const std::string title = folded(title_raw);
    const std::string query = folded(query_raw);
    if (query.size() < 3) return false;
    if (title == query || title.rfind(query, 0) == 0) return true;
    for (std::size_t at = title.find(query); at != std::string::npos;
         at = title.find(query, at + 1))
        if (word_start(title, at)) return true;
    return false;
}
inline std::vector<Row> rank(std::vector<Row> rows, std::string_view raw,
                             std::optional<Row> start,
                             std::optional<Row> link = std::nullopt) {
    const Scoped scoped = scoped_query(raw);
    const std::string query = [&] {
        std::string q = scoped.query;
        while (!q.empty() && q.front() == ' ') q.erase(q.begin());
        while (!q.empty() && q.back() == ' ') q.pop_back();
        return q;
    }();
    std::erase_if(rows, [&](const Row& r) { return !in_scope(r.kind, scoped.prefix); });
    if (query.empty()) {
        std::erase_if(rows, [](const Row& r) { return r.kind == Kind::Child; });
        for (Row& r : rows) r.score = kind_bias(r.kind);
        std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
            if (a.score != b.score) return a.score > b.score;
            return a.source < b.source;
        });
        if (scoped.prefix.empty() && start) rows.insert(rows.begin(), *start);
        if (!scoped.prefix.empty() && rows.size() > 60) rows.resize(60);
        return rows;
    }
    std::vector<Row> matched;
    for (Row& r : rows)
        if (const auto s = score(r, query)) {
            r.score = *s;
            matched.push_back(std::move(r));
        }
    std::stable_sort(matched.begin(), matched.end(), [](const Row& a, const Row& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.source < b.source;
    });
    if (!scoped.prefix.empty()) {
        if (matched.size() > 60) matched.resize(60);
        return matched;
    }
    std::vector<Row> out;
    if (link) out.push_back(*link);
    const auto take = [&](auto&& want) {
        std::vector<Row> kept;
        for (Row& r : matched)
            if (want(r)) out.push_back(std::move(r));
            else kept.push_back(std::move(r));
        matched = std::move(kept);
    };
    take([&](const Row& r) {
        return r.kind == Kind::Space && folded(r.title) == folded(query);
    });
    take([&](const Row& r) {
        return (r.kind == Kind::Thread || r.kind == Kind::Tab ||
                r.kind == Kind::Child) &&
               strong(r.title, query);
    });
    take([&](const Row& r) {
        return r.kind == Kind::Space &&
               folded(r.title).rfind(folded(query), 0) == 0;
    });
    if (start) out.push_back(*start);
    std::vector<std::pair<Kind, int>> counts;
    for (Row& r : matched) {
        if (r.kind == Kind::Terminal || r.kind == Kind::File ||
            r.kind == Kind::PastChat || r.kind == Kind::Site) {
            if (query.size() < 2) continue;
            int& n = [&]() -> int& {
                for (auto& [k, c] : counts)
                    if (k == r.kind) return c;
                counts.emplace_back(r.kind, 0);
                return counts.back().second;
            }();
            if (++n > 5) continue;
        }
        out.push_back(std::move(r));
    }
    return out;
}
}  // namespace oracle

static bool same_rows(const std::vector<Row>& a, const std::vector<Row>& b,
                      const char* what) {
    if (a.size() != b.size()) {
        std::printf("FAIL: %s: %zu rows against the oracle's %zu\n", what,
                    a.size(), b.size());
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        const Row& x = a[i];
        const Row& y = b[i];
        if (x.kind != y.kind || x.id != y.id || x.title != y.title ||
            x.detail != y.detail || x.keywords != y.keywords ||
            x.chord != y.chord || x.source != y.source || x.score != y.score) {
            std::printf("FAIL: %s: row %zu is %s/%.17g, the oracle has "
                        "%s/%.17g\n",
                        what, i, x.id.c_str(), x.score, y.id.c_str(), y.score);
            return false;
        }
    }
    return true;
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
    Row space = row(Kind::Space, "sp", "Grower Money", 0, "", "go to space switch jump");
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

    // The prepared corpus answers exactly what rebuilding every row a
    // query answered. The fixture leans on ties on purpose -- repeated
    // titles, shared sources, the same words in title, keywords and
    // detail -- because a changed tie-break wouldn't show in a corpus
    // where every score is distinct.
    {
        std::vector<Row> corpus = {
            row(Kind::Command, "cmd-new", "New Task", 0, "File", "new task"),
            row(Kind::Space, "sp-exact", "Harbor", 5, "", "go to space switch jump"),
            row(Kind::Space, "sp-prefix", "Harbor Lights", 5, "", "go to space"),
            row(Kind::Thread, "tie-a", "the quota shard", 7, "archived"),
            row(Kind::Thread, "tie-b", "the quota shard", 7, "archived"),
            row(Kind::Thread, "tie-c", "the quota shard", 6, "archived"),
            row(Kind::Tab, "tie-tab", "the quota shard", 8, "running"),
            row(Kind::Child, "kid-strong", "harbor child", 9, "Sub-agent of harbor"),
            row(Kind::Thread, "tagged", "[P] Fix-The_Thing [x]", 10, "running"),
            row(Kind::Thread, "longtag", "[longer] harbor decision before it", 11),
            row(Kind::Thread, "decision", "needs a decision before it", 12),
            row(Kind::Thread, "empty-title", "", 13, "harbor"),
            row(Kind::Settings, "kw", "Keyboard", 14, "Settings", "shortcuts harbor"),
            row(Kind::View, "view-harbor", "Harbor view", 15, "Sidebar", "harbor"),
            row(Kind::Issue, "issue", "D123 harbor", 16),
            row(Kind::Chat, "chat", "harbor chat", 17),
            row(Kind::Link, "link-row", "harbor link", 18),
            row(Kind::Thread, "uni", "caf\xc3\xa9 harbor \xe2\x80\x94 lights", 19),
            row(Kind::Thread, "slashes", "src/harbor.lights/audit", 20),
        };
        corpus[0].chord = "Cmd+N";
        const char* words[] = {"the", "harbor", "quota", "shard", "ledger",
                               "decision", "lights", "export", "audit",
                               "thread", "fix", "a", "before", "needs"};
        const Kind kinds[] = {Kind::Thread, Kind::Tab, Kind::Child,
                              Kind::Command, Kind::Settings, Kind::View,
                              Kind::Space, Kind::Terminal, Kind::File,
                              Kind::PastChat, Kind::Site, Kind::Chat};
        unsigned state = 12345;
        const auto next = [&] {
            state = state * 1664525u + 1013904223u;
            return state >> 16;
        };
        for (int i = 0; i < 420; ++i) {
            std::string title;
            const int n = 1 + static_cast<int>(next() % 4);
            for (int w = 0; w < n; ++w) {
                if (!title.empty()) title += next() % 5 == 0 ? "-" : " ";
                title += words[next() % 14];
            }
            if (i % 37 == 0) title = "[P] " + title;
            if (i % 11 == 0) title = "the quota shard";  // more exact ties
            Row r = row(kinds[i % 12], "g" + std::to_string(i), title,
                        100 + i / 2,  // shared sources keep stability honest
                        i % 3 == 0 ? "archived harbor" : "running",
                        i % 4 == 0 ? "shortcut quota" : "");
            if (i % 17 == 0) r.chord = "Cmd+K";
            corpus.push_back(std::move(r));
        }
        const auto candidates = prepare(corpus);
        Row link = row(Kind::Link, "link:D123", "Open D123", -2, "tracker");
        const char* queries[] = {
            "", "   ", "\t", "t", "th", "the", "the quota", "the quota shard",
            "harbor", "HARBOR", " harbor ", "hq", "hl", "decision before",
            "needs a decision", "fix the", "fix-the", "a", "zzq", "quota shard audit",
            "shortcuts", "archived", "running", "switch", "go to space",
            "chat:", "chat: harbor", "chat:the", "term:", "term: harbor",
            "file: the", "site: quota", "TERM: harbor", "chat:   ",
            "D123", "src/harbor", "harbor.lights", "caf\xc3\xa9", "e e e",
            "thethethe", "new task",
        };
        for (const char* q : queries) {
            const bool typed =
                std::string(q).find_first_not_of(" \t") != std::string::npos;
            Row synth = row(Kind::NewSession, typed ? "start" : "new",
                            typed ? std::string("Start session: ") + q
                                  : "New conversation",
                            -1, typed ? "Hanabi" : "");
            const auto with_link =
                std::string(q) == "D123" || std::string(q) == "harbor"
                    ? std::optional<Row>(link)
                    : std::nullopt;
            CHECK(same_rows(rank_prepared(candidates, q, synth, with_link),
                            oracle::rank(corpus, q, synth, with_link), q));
            // And with no synthetic row at all, which scoped queries use.
            CHECK(same_rows(rank_prepared(candidates, q, std::nullopt, with_link),
                            oracle::rank(corpus, q, std::nullopt, with_link), q));
        }
        // Ranking didn't touch the corpus it scored.
        CHECK(candidates[8].folded_title == "fix the thing");
        CHECK(candidates[3].row.score == 0);

        // The one row the empty palette holds back. The corpus keeps it,
        // so an empty or blank query hides it and any typed query scores
        // it, with the source gap the old rebuild never left.
        auto held = candidates;
        held[0].typed_only = true;
        std::vector<Row> without(corpus.begin() + 1, corpus.end());
        CHECK(same_rows(rank_prepared(held, "", start),
                        oracle::rank(without, "", start), "typed-only empty"));
        CHECK(same_rows(rank_prepared(held, "  ", start),
                        oracle::rank(without, "  ", start), "typed-only blank"));
        CHECK(same_rows(rank_prepared(held, "new", go),
                        oracle::rank(corpus, "new", go), "typed-only typed"));
        CHECK(same_rows(rank_prepared(held, "chat:", go),
                        oracle::rank(corpus, "chat:", go), "typed-only scoped"));
    }

    // The cache the keystroke rides: a new query isn't a new corpus, and
    // a moved revision or tab list is. This is the count that was 3,772
    // rows a keystroke in the sweep, so the test counts builds rather
    // than trusting a clock to notice one.
    {
        struct Key {
            int catalog = 0;
            std::vector<std::string> tabs;
            bool operator==(const Key&) const = default;
        };
        Corpus<Key> cache;
        int builds = 0;
        const auto build = [&] {
            ++builds;
            return prepare(std::vector<Row>{
                row(Kind::Thread, "t", "the quota shard", 1)});
        };
        const Key first{1, {"a"}};
        for (const char* q : {"", "t", "th", "the", "the quota", ""})
            CHECK(!rank_prepared(cache.get(first, build), q, start).empty());
        CHECK(builds == 1);
        CHECK(cache.rebuilds() == 1);
        cache.get(Key{2, {"a"}}, build);       // the catalog moved
        CHECK(builds == 2);
        cache.get(Key{2, {"a", "b"}}, build);  // a tab opened
        CHECK(builds == 3);
        cache.get(Key{2, {"a", "b"}}, build);
        CHECK(builds == 3);
        cache.clear();  // closing the palette drops the archive's titles
        CHECK(cache.empty());
        cache.get(Key{2, {"a", "b"}}, build);
        CHECK(builds == 4);
    }

    // Pages and the > habit. An empty query lists one page, a typed
    // query searches the subtree under it, and > keeps actions while
    // dropping threads, settings and the synthetic row -- uncapped,
    // unlike the scoped prefixes.
    {
        std::vector<Row> paged = rows;
        Row parent = row(Kind::Command, "thread", "Current thread", 20);
        parent.opens = "thread";
        paged.push_back(parent);
        Row copy = row(Kind::Command, "thread:copy", "Copy", 21,
                       "Current thread");
        copy.page = "thread";
        copy.opens = "thread/copy";
        paged.push_back(copy);
        Row leaf = row(Kind::Command, "thread:copy_id", "Copy Session ID",
                       22, "Current thread");
        leaf.page = "thread/copy";
        paged.push_back(leaf);
        for (int i = 0; i < 90; ++i)
            paged.push_back(row(Kind::Command, "act" + std::to_string(i),
                                "Harbor action " + std::to_string(i),
                                200 + i));
        // Empty at the top: the parent, never its children.
        const auto top = rank(paged, "", start);
        CHECK(has(top, "thread") && !has(top, "thread:copy") &&
              !has(top, "thread:copy_id"));
        // Typed at the top, the leaf two pages deep answers to its name.
        CHECK(has(rank(paged, "copy session", go), "thread:copy_id"));
        // Inside a page an empty query is that page, and typing stays
        // in its subtree rather than leaking back to the catalog.
        const auto inside = rank(paged, "", start, std::nullopt, "thread");
        CHECK(inside.size() == 1 && inside[0].id == "thread:copy");
        const auto searched =
            rank(paged, "copy", go, std::nullopt, "thread");
        CHECK(has(searched, "thread:copy_id") && !has(searched, "start") &&
              !has(searched, "t1"));
        // > alone lists the top's actions, >harbor ranks every match.
        const auto bare = rank(paged, ">", go);
        CHECK(!bare.empty());
        for (const Row& r : bare) CHECK(r.kind == Kind::Command);
        CHECK(!has(bare, "thread:copy_id"));
        const auto many_actions = rank(paged, "> harbor", go);
        CHECK(many_actions.size() >= 90);
        for (const Row& r : many_actions) CHECK(r.kind == Kind::Command);
        CHECK(has(rank(paged, " >copy session", go), "thread:copy_id"));
        // A > that isn't leading stays ordinary typed text.
        CHECK(!scoped_query("a > b").actions_only);
        CHECK(scoped_query("> x").actions_only);
    }

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
