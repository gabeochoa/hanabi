#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

#include "../../src/core/sidebar_query.h"
#include "../../src/search/suggestions.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace sq = hanabi::sidebar_query;

// 2026-10-02 14:30 local, built in local time so the test holds in any zone.
static std::int64_t at(int y, int mo, int d, int h, int mi) {
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_isdst = -1;
    return static_cast<std::int64_t>(std::mktime(&tm));
}

static void test_plain_words_pass_through() {
    const auto q = sq::parse("  deploy   staging ", at(2026, 10, 2, 14, 30));
    CHECK(!q.hasDay);
    CHECK(q.text == "deploy staging");
    CHECK(q.admits(0));
}

static void test_today_and_yesterday_are_local_days() {
    const std::int64_t now = at(2026, 10, 2, 14, 30);
    const auto today = sq::parse("last_active:today", now);
    CHECK(today.hasDay && today.text.empty());
    CHECK(today.admits(at(2026, 10, 2, 0, 0)));
    CHECK(today.admits(at(2026, 10, 2, 23, 59)));
    CHECK(!today.admits(at(2026, 10, 1, 23, 59)));
    CHECK(!today.admits(at(2026, 10, 3, 0, 0)));
    const auto yday = sq::parse("Last_Active:YESTERDAY ship", now);
    CHECK(yday.hasDay && yday.text == "ship");
    CHECK(yday.admits(at(2026, 10, 1, 9, 0)));
    CHECK(!yday.admits(at(2026, 10, 2, 9, 0)));
}

static void test_a_date_is_that_calendar_day() {
    const auto q = sq::parse("ledger last_active:2026-09-30", at(2026, 10, 2, 14, 30));
    CHECK(q.hasDay && q.text == "ledger");
    CHECK(q.admits(at(2026, 9, 30, 12, 0)));
    CHECK(!q.admits(at(2026, 9, 29, 23, 0)));
    CHECK(!q.admits(at(2026, 10, 1, 0, 0)));
}

static void test_a_value_it_does_not_know_is_named_not_searched() {
    const std::int64_t now = at(2026, 10, 2, 14, 30);
    // Settled (trailing space): a bad closed value is named ignored and
    // behaves as absent, rather than narrowing the list to nothing.
    const auto bad = sq::parse("last_active:someday ", now);
    CHECK(!bad.hasDay && bad.text.empty() && bad.ignored.size() == 1);
    const auto feb30 = sq::parse("last_active:2026-02-30 ", now);
    CHECK(!feb30.hasDay && feb30.ignored.size() == 1);
    // A bare operator is pending: the caret is still in it.
    const auto bare = sq::parse("last_active:", now);
    CHECK(!bare.hasDay && bare.text.empty() && bare.pending.size() == 1);
    // An unknown key stays free text.
    CHECK(sq::parse("TODO: rewrite", now).text == "TODO: rewrite");
}

// The list options menu writes the same token the field reads (D54).
static void test_the_menu_writes_the_typed_token() {
    namespace sq = hanabi::sidebar_query;
    CHECK(sq::last_active_value("shard LAST_ACTIVE:Today") == "today");
    CHECK(sq::last_active_value("shard").empty());
    CHECK(sq::with_last_active("shard", "today") == "shard last_active:today");
    CHECK(sq::with_last_active("shard last_active:today more", "2026-09-30") ==
          "shard more last_active:2026-09-30");
    CHECK(sq::with_last_active("Last_Active:yesterday", "") == "");
    CHECK(sq::with_last_active("", "yesterday") == "last_active:yesterday");
    CHECK(sq::with_last_active("last_active: x", "") == "last_active: x");  // a bare word is prose
}

// The reference's grammar mirrored in iss-xxxx: space:, is:needs-me,
// is:mine, within:, has:files, `-` exclusion and comma any-of.
static sq::Query::Facts facts(std::int64_t updated, const char* space, bool needsMe) {
    sq::Query::Facts f;
    f.updatedAt = updated;
    f.spaceGroup = space;
    f.needsMe = needsMe;
    return f;
}

static void test_reference_filters() {
    const std::int64_t now = at(2026, 10, 2, 14, 30);  // a Friday
    const auto inSpace = facts(at(2026, 10, 2, 9, 0), "space:12345", false);
    const auto noSpace = facts(at(2026, 10, 2, 9, 0), "", false);
    const auto needsMe = facts(at(2026, 10, 2, 9, 0), "", true);

    const auto space = sq::parse("space:12345 ship", now);
    CHECK(space.text == "ship" && space.filters.size() == 1);
    CHECK(space.admitsRow(inSpace));
    CHECK(!space.admitsRow(noSpace));
    CHECK(sq::parse("SPACE:12345", now).admitsRow(inSpace));

    const auto nm = sq::parse("is:needs-me", now);
    CHECK(nm.admitsRow(needsMe));
    CHECK(!nm.admitsRow(inSpace));
    CHECK(sq::parse("is:mine", now).admitsRow(noSpace));  // the viewer's own rows
    const auto notMine = sq::parse("-is:mine", now);
    CHECK(!notMine.admitsRow(noSpace));

    // Any-of inside one token; exclusion of either.
    CHECK(sq::parse("space:999,12345", now).admitsRow(inSpace));
    CHECK(!sq::parse("space:999,888", now).admitsRow(inSpace));
    CHECK(!sq::parse("-space:999,12345", now).admitsRow(inSpace));
    CHECK(sq::parse("-space:999,12345", now).admitsRow(noSpace));
    CHECK(!sq::parse("-is:needs-me", now).admitsRow(needsMe));
    // `mine` inside a list narrows, never widens.
    CHECK(!sq::parse("is:needs-me,mine", now).admitsRow(inSpace));
    CHECK(sq::parse("is:needs-me,mine", now).admitsRow(needsMe));

    // within:7d = today and the 6 whole days before it.
    const auto within = sq::parse("within:7d", now);
    CHECK(within.admits(at(2026, 10, 2, 0, 0)));
    CHECK(within.admits(at(2026, 9, 26, 0, 0)));
    CHECK(!within.admits(at(2026, 9, 25, 23, 59)));
    CHECK(!within.admits(at(2026, 10, 3, 0, 0)));
    CHECK(sq::parse("within:1d", now).admits(at(2026, 10, 2, 8, 0)));
    CHECK(!sq::parse("within:1d", now).admits(at(2026, 10, 1, 23, 0)));
    CHECK(sq::parse("within:\"30 days\"", now).admits(at(2026, 9, 5, 8, 0)));
    CHECK(!sq::parse("-within:7d", now).admits(at(2026, 10, 2, 8, 0)));
    CHECK(sq::parse("-within:7d", now).admits(at(2026, 9, 1, 8, 0)));

    // has:files parses and is recorded, but a list row cannot answer it:
    // unknown neither admits-by-fact nor refuses (held back, not a match).
    const auto files = sq::parse("has:files", now);
    CHECK(files.filters.size() == 1 && files.text.empty());
    CHECK(files.admitsRow(inSpace));
    sq::Query::Facts withFiles = inSpace;
    withFiles.hasFiles = true;
    sq::Query::Facts withoutFiles = inSpace;
    withoutFiles.hasFiles = false;
    CHECK(files.admitsRow(withFiles));
    CHECK(!files.admitsRow(withoutFiles));
    CHECK(!sq::parse("-has:files", now).admitsRow(withFiles));

    // A settled bad value is named ignored; a trailing partial one is
    // held back. Nothing typed is silently dropped either way.
    CHECK(sq::parse("within:foo ", now).ignored.size() == 1);
    CHECK(sq::parse("within:0d ", now).filters.empty());
    CHECK(sq::parse("has:pizza ", now).ignored.size() == 1);
    CHECK(sq::parse("has:hu", now).pending.size() == 1);
    CHECK(sq::parse("has:hu", now).ignored.empty());
    CHECK(sq::parse("attention:rev", now).pending.size() == 1);
    CHECK(sq::parse("from:", now).pending.size() == 1);
    CHECK(sq::parse("is:pinned", now).filters.size() == 1);
    CHECK(sq::parse("-foo", now).text == "-foo");
    // Tokens AND.
    CHECK(!sq::parse("space:12345 is:needs-me", now).admitsRow(inSpace));
}

static void test_the_whole_grammar() {
    const std::int64_t now = at(2026, 10, 2, 14, 30);  // a Friday
    sq::Query::Facts f;
    f.updatedAt = at(2026, 10, 2, 9, 0);
    f.spaceGroup = "space:12345";
    f.spaceName = "Grower Money";
    f.sectionLabels = {"Pinned", "Recents"};
    f.pinned = true; f.archived = true; f.running = true;
    f.state = "working"; f.harness = "native"; f.originWire = "chat";
    f.hasLink = true; f.hasDiff = true; f.hasChildren = true; f.hasNode = true;
    f.people = std::vector<std::string>{"me", "samlee", "Sam"};
    f.tags = std::vector<std::string>{"launch"};
    f.labels = std::vector<std::string>{"a,b"};

    // The live checks the audit named: plain has:link and in:Recents are
    // answered by the typed rules, a bare from: is pending, and a trailing
    // attention:rev does not empty the sessions.
    CHECK(sq::parse("has:link", now).admitsRow(f));
    CHECK(sq::parse("in:Recents", now).admitsRow(f));
    CHECK(sq::parse("in:pinned", now).admitsRow(f));
    CHECK(!sq::parse("in:Archived", now).admitsRow(f));
    CHECK(sq::parse("attention:rev", now).admitsRow(f));

    // A pin outranks archive.
    CHECK(!sq::parse("is:archived", now).admitsRow(f));
    CHECK(sq::parse("is:home", now).admitsRow(f));
    CHECK(sq::parse("is:pinned,running", now).admitsRow(f));
    CHECK(!sq::parse("-is:pinned", now).admitsRow(f));
    CHECK(sq::parse("is:session,root", now).admitsRow(f));
    CHECK(sq::parse("has:diffs,children,node", now).admitsRow(f));
    CHECK(sq::parse("state:working harness:native origin:chat", now).admitsRow(f));
    CHECK(sq::parse("source:chat", now).admitsRow(f));
    CHECK(sq::parse("space:\"grower money\"", now).admitsRow(f));
    CHECK(sq::parse("space:grower", now).admitsRow(f));
    CHECK(sq::parse("from:@samlee tag:launch", now).admitsRow(f));
    CHECK(sq::parse("from:me", now).admitsRow(f));
    // label: keeps its comma; repeats would AND.
    CHECK(sq::parse("label:a,b", now).admitsRow(f));
    // One bad alternative rejects the whole token, named.
    CHECK(sq::parse("is:pinned,pizza ", now).ignored.size() == 1);
    // Duplicates dedupe; quotes keep a comma inside a value.
    CHECK(sq::parse("is:pinned is:pinned", now).filters.size() == 1);
    CHECK(sq::parse("space:\"a,b\"", now).filters.at(0).values.size() == 1);
    // Retired operators parse so they can be named.
    const auto retired = sq::parse("workspace:foo category:x ", now);
    CHECK(retired.ignored.size() == 2 && retired.filters.empty());
    CHECK(retired.ignored_line().rfind("Ignored: workspace:foo", 0) == 0);
    // What this client cannot answer is named, never guessed.
    const auto here = sq::parse("from:janet tag:x harness:native has:humans is:chat",
                                now, sq::Availability::in_this_client());
    CHECK(here.ignored.size() == 5 && here.filters.empty());
    CHECK(sq::parse("has:link", now, sq::Availability::in_this_client()).filters.size() == 1);
    // Unknown people fail positive filters and are not refused by -from:.
    sq::Query::Facts unknown = f; unknown.people.reset();
    CHECK(!sq::parse("from:janet", now).admitsRow(unknown));
    CHECK(sq::parse("-from:janet", now).admitsRow(unknown));
    // A cold Space walk fails open.
    sq::Query::Facts cold = f; cold.spaceKnown = false;
    CHECK(sq::parse("space:999", now).admitsRow(cold));

    // Dates in the reader's calendar.
    CHECK(sq::parse("on:today", now).admits(f.updatedAt));
    CHECK(sq::parse("before:today", now).admits(at(2026, 10, 1, 9, 0)));
    CHECK(!sq::parse("before:today", now).admits(f.updatedAt));
    CHECK(sq::parse("after:yesterday", now).admits(f.updatedAt));
    CHECK(sq::parse("during:last week", now).admits(at(2026, 9, 23, 9, 0)));
    CHECK(sq::parse("during:last week ship", now).text == "ship");
    CHECK(sq::parse("during:2026", now).admits(f.updatedAt));
    CHECK(sq::parse("during:2026-10", now).admits(f.updatedAt));
    CHECK(sq::parse("on:10/2/2026", now).admits(f.updatedAt));
    CHECK(sq::parse("on:10/2", now).admits(f.updatedAt));
    CHECK(sq::parse("on:oct2", now).admits(f.updatedAt));
    CHECK(sq::parse("during:oct", now).admits(f.updatedAt));
    CHECK(sq::parse("on:friday", now).admits(f.updatedAt));
    CHECK(sq::parse("on:thu", now).admits(at(2026, 10, 1, 9, 0)));
    CHECK(sq::parse("within:30 days", now).admits(at(2026, 9, 5, 9, 0)));
    CHECK(sq::parse("within:30-days", now).admits(at(2026, 9, 5, 9, 0)));
    CHECK(sq::parse("last_active:7d", now).admits(at(2026, 9, 30, 9, 0)));
    // Repeats intersect, negation negates, no clock meets nothing.
    CHECK(!sq::parse("last_active:today last_active:yesterday", now).admits(f.updatedAt));
    CHECK(!sq::parse("-last_active:today", now).admits(f.updatedAt));
    CHECK(!sq::parse("-on:today", now).admits(0));
    CHECK(!sq::parse("before:2020 after:2026", now).admits(f.updatedAt));

    // Free terms: interior one-character terms drop, the last term is a
    // prefix only while the caret still grows it, quotes are not a phrase.
    const auto terms = sq::parse("a harbor x lig", now);
    CHECK(terms.terms.size() == 2 && terms.last_term_prefix);
    CHECK(!sq::parse("harbor ", now).last_term_prefix);
    CHECK(sq::parse("\"harbor lights\"", now).text == "harbor lights");
    CHECK(sq::parse("is:unread last_active:today within:7d", now).filter_count() == 3);
    CHECK(sq::parse("is:child", now).asks_for_children());
    CHECK(sq::toggled_token("ship", "is:unread") == "ship is:unread");
    CHECK(sq::toggled_token("ship is:unread", "is:unread") == "ship");
}

static void test_recent_searches() {
    namespace search = hanabi::search;
    std::vector<std::string> history;
    history = search::remembered(history, "  harbor lights  ");
    history = search::remembered(history, "is:unread quota");
    // Choosing an old search moves it to the front in its new
    // spelling, rather than keeping both.
    history = search::remembered(history, "Harbor Lights");
    CHECK(history == (std::vector<std::string>{"Harbor Lights",
                                                "is:unread quota"}));
    CHECK(search::remembered(history, "   ") == history);
    CHECK(search::remembered(history, "one\ntwo") == history);
    CHECK(search::remembered(history, std::string(241, 'x')) == history);
    for (int i = 0; i < 20; ++i)
        history = search::remembered(history, "q" + std::to_string(i));
    CHECK(history.size() == search::kSearchHistoryMax);
    CHECK(history.front() == "q19");
    // The empty field offers the recent list; a typed field keeps its
    // keys for the results and the operator help.
    const auto offered = search::history_suggestions("", history);
    CHECK(offered.history && offered.rows.size() == 8);
    CHECK(offered.rows[0].query == "q19");
    CHECK(search::history_suggestions("q1", history).rows.empty());
    CHECK(search::history_suggestions("", {}).rows.empty());
}

int main() {
    test_the_menu_writes_the_typed_token();
    setenv("TZ", "America/New_York", 1);
    tzset();
    test_plain_words_pass_through();
    test_today_and_yesterday_are_local_days();
    test_a_date_is_that_calendar_day();
    test_a_value_it_does_not_know_is_named_not_searched();
    test_reference_filters();
    test_the_whole_grammar();
    test_recent_searches();
    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
