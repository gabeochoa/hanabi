
#include <cstdio>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "../../src/api/web_experiments.h"
#include "../../src/ui/experiments.h"
#include "../../src/ui/settings_catalog.h"
#include "../../src/ui/web_capabilities.h"

static int g_failures = 0;
static int g_checks = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        ++g_checks;                                                    \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

namespace cat = hanabi::settings_catalog;
using cat::Focus;
using cat::Pane;
using cat::Stops;
using cat::Zone;

static void test_every_row_lands_in_a_pane_that_exists() {
    for (const cat::Row& r : cat::kRows) {
        bool found = false;
        for (const cat::PaneInfo& m : cat::kPanes)
            if (m.pane == r.pane) found = true;
        if (!found) std::printf("  orphan row: %s\n", r.id);
        CHECK(found);
    }
}

static void test_row_ids_are_unique() {
    std::set<std::string_view> seen;
    for (const cat::Row& r : cat::kRows) {
        const bool fresh = seen.insert(r.id).second;
        if (!fresh) std::printf("  duplicate row id: %s\n", r.id);
        CHECK(fresh);
    }
    CHECK(seen.size() == cat::kRows.size());
}

static void test_pane_slugs_are_unique_and_resolvable() {
    std::set<std::string_view> seen;
    for (const cat::PaneInfo& m : cat::kPanes) {
        CHECK(seen.insert(m.slug).second);
        CHECK(cat::is_known_slug(m.slug) == m.listed);
        if (m.listed) CHECK(cat::pane_from_slug(m.slug) == m.pane);
    }
    // A registered pane with no feature is not offered, and its slug lands
    // somewhere true rather than on an empty page.
    CHECK(!cat::is_known_slug("speech"));
    CHECK(cat::pane_from_slug("speech") == Pane::General);
    CHECK(!cat::is_known_slug("taskBoard"));
    // Labels moved, slugs did not, and the names a reader arrives with land.
    CHECK(cat::pane_from_slug("shortcuts") == Pane::Shortcuts);
    CHECK(cat::pane_from_slug("keyboard") == Pane::Shortcuts);
    CHECK(cat::pane_from_slug("ai-chats") == Pane::Chat);
    CHECK(cat::pane_from_slug("chat-behavior") == Pane::Chat);
    CHECK(cat::pane_from_slug("harness") == Pane::Model);
    CHECK(cat::pane_from_slug("experiments") == Pane::Labs);
    CHECK(cat::pane_from_slug("backend") == Pane::Connection);
    CHECK(cat::pane_from_slug("connection") == Pane::Connection);
    CHECK(std::string_view(cat::pane_info(Pane::Connection).label) == "Connection");
    CHECK(cat::find_row("endpoint") != nullptr &&
          !cat::find_row("endpoint")->readout);
    CHECK(cat::pane_from_slug("") == Pane::General);
}

static void test_pane_list_is_grouped() {
    std::set<int> closed;
    int previous = -1;
    for (const cat::PaneInfo& m : cat::kPanes) {
        const int g = static_cast<int>(m.group);
        if (g != previous) {
            const bool reopened = closed.count(g) > 0;
            if (reopened)
                std::printf("  group %s appears twice\n",
                            cat::group_heading(m.group));
            CHECK(!reopened);
            if (previous >= 0) closed.insert(previous);
            previous = g;
        }
    }
    CHECK(previous >= 0);
}

static void test_every_pane_has_a_row_unless_it_says_otherwise() {
    for (const cat::PaneInfo& m : cat::kPanes) {
        const size_t n = cat::rows_in(m.pane).size();
        if (m.listed) {
            if (n == 0) std::printf("  empty pane: %s\n", m.label);
            CHECK(n > 0);
        } else {
            // An unlisted pane has no feature, so it can have no rows: a row
            // there would be a switch nothing obeys.
            CHECK(n == 0);
        }
        // Every row sits in a named card, and a section never reopens.
        std::set<std::string_view> closed;
        std::string_view open;
        for (const cat::Row* r : cat::rows_in(m.pane)) {
            CHECK(std::string_view(r->section).size() > 0);
            if (r->section != open) {
                CHECK(closed.count(r->section) == 0);
                if (!open.empty()) closed.insert(open);
                open = r->section;
            }
        }
    }
    // The whole registry, and the part of it a reader is offered.
    CHECK(cat::kPaneCount == 29);
    CHECK(cat::listed_count() == 22);
    CHECK(cat::pane_at(0) == Pane::General);
    CHECK(cat::pane_at(static_cast<int>(cat::listed_count()) - 1) == Pane::Sync);
    for (size_t i = 0; i < cat::listed_count(); ++i)
        CHECK(cat::pane_index(cat::pane_at(static_cast<int>(i))) ==
              static_cast<int>(i));
}

static void test_rows_in_returns_catalogue_order() {
    // General is the app itself now. The eleven rows that used to sit here
    // are filed where a reader would look for them.
    const auto general = cat::rows_in(Pane::General);
    CHECK(general.size() == 6);
    CHECK(std::string_view(general[0]->id) == "compress_runs");
    CHECK(std::string_view(general[1]->id) == "open_at_login");
    CHECK(std::string_view(general[2]->id) == "restore_tabs");
    CHECK(std::string_view(general[3]->id) == "confirm_quit");
    CHECK(std::string_view(general[4]->id) == "preview_tabs");
    CHECK(std::string_view(general[5]->id) == "double_click_tab_handle_zoom");
    const auto filed = [](const char* id) { return cat::find_row(id)->pane; };
    CHECK(filed("send_key") == Pane::Shortcuts);
    CHECK(filed("disclosure_chips") == Pane::Composer);
    CHECK(filed("timestamps") == Pane::Chat);
    CHECK(filed("escape_stops") == Pane::Chat);
    CHECK(filed("sort_order") == Pane::Sidebar);
    CHECK(filed("thread_colours") == Pane::Sidebar);
    CHECK(filed("find_newest") == Pane::Search);
    CHECK(filed("native_diffs") == Pane::Companion);
    CHECK(filed("context_detail") == Pane::Model);
    CHECK(filed("send_chords") == Pane::Labs);
    CHECK(filed("export_prefs") == Pane::Sync);
    CHECK(filed("inbox_triage") == Pane::Shortcuts);
    // The minimap stays in Chat Behavior. Whether it is leaving soon is a
    // product call, not parity's, and the pane is registered for the day
    // someone makes it.
    CHECK(filed("minimap") == Pane::Chat);
}

static void test_gaps_admit_what_is_missing() {
    std::set<std::string_view> seen;
    for (const cat::Gap& g : cat::kGaps) {
        CHECK(seen.insert(g.id).second);
        CHECK(cat::pane_info(g.pane).listed);
        // The title and badge carry the admission; a detail appears only
        // where it tells the reader something they can do instead, and
        // then it's a sentence rather than a fragment.
        CHECK(std::string_view(g.title).size() > 0);
        CHECK(std::string_view(g.keywords).size() > 0);
        CHECK(std::string_view(g.detail).empty() ||
              std::string_view(g.detail).back() == '.');
        CHECK(std::string_view(cat::badge_label(g.badge)).size() > 0);
        // A gap is never also a row.
        CHECK(cat::find_row(g.id) == nullptr);
    }
    // Search answers a missing feature with the admission, ranked under
    // any real row that matches as well.
    const auto speech = cat::search("speech");
    CHECK(!speech.empty());
    CHECK(speech[0].gap != nullptr);
    const auto hidden = cat::search("hidden sessions");
    CHECK(!hidden.empty() && hidden[0].row != nullptr);  // built now
    const auto index = cat::search("maximum index size");
    CHECK(!index.empty() && index[0].row != nullptr &&
          std::string_view(index[0].row->id) == "message_index_size");
    // "server" is the question the origin marks exist for.
    bool sawAccount = false;
    for (const auto& h : cat::search("server"))
        if (h.row != nullptr && h.row->origin == cat::Origin::Account)
            sawAccount = true;
    CHECK(sawAccount);
}

static void test_every_origin_says_something() {
    for (const cat::Row& r : cat::kRows) {
        CHECK(std::string_view(cat::origin_mark(r.origin)).size() > 0);
        CHECK(std::string_view(cat::origin_help(r.origin)).size() > 0);
    }
    CHECK(std::string_view(cat::origin_mark(cat::Origin::Device)) ==
          "On this Mac");
    CHECK(std::string_view(cat::origin_mark(cat::Origin::Account)) ==
          "On your account");
    CHECK(std::string_view(cat::origin_mark(cat::Origin::Sent)) ==
          "Sent to the server");
    CHECK(std::string_view(cat::origin_mark(cat::Origin::FromServer)) ==
          "From the server");
    // The legend derives from the pane, so it names only what is drawn.
    CHECK(cat::origins_in(Pane::General).size() == 1);
    CHECK(cat::origins_in(Pane::Notifications).size() == 2);
    CHECK(cat::origins_in(Pane::Model).size() == 3);
}

static void test_account_rows_are_the_synced_ones() {
    // Only what the synced document actually carries may claim the account.
    for (const char* id : {"notify_finished", "run_chime", "sort_order"}) {
        const cat::Row* r = cat::find_row(id);
        CHECK(r != nullptr);
        if (r) CHECK(r->origin == cat::Origin::Account);
    }
    // These claimed the account for a year and synced nowhere.
    for (const char* id : {"yap", "notify_sound", "memory_backend", "auto_archive",
                           "palette", "font", "accent", "timestamps"}) {
        const cat::Row* r = cat::find_row(id);
        CHECK(r != nullptr);
        if (r) CHECK(r->origin == cat::Origin::Device);
    }
    // A launch pick is chosen here and stamped on a create; memory files
    // were never this Mac's. Both used to read as the account.
    CHECK(cat::find_row("default_model")->origin == cat::Origin::Sent);
    CHECK(cat::find_row("default_effort")->origin == cat::Origin::Sent);
    CHECK(cat::find_row("memory_files")->origin == cat::Origin::FromServer);
    CHECK(cat::find_row("autocompact")->origin == cat::Origin::FromServer);
    for (const char* id : {"identity", "new_line", "version"}) {
        const cat::Row* r = cat::find_row(id);
        CHECK(r != nullptr);
        if (r) CHECK(r->readout);
    }
}

static void test_empty_query_is_not_a_query() {
    CHECK(cat::search("").empty());
    CHECK(cat::search("   ").empty());
    CHECK(cat::search("\t \n").empty());
}

static void test_a_query_that_matches_nothing_returns_nothing() {
    const auto hits = cat::search("xyzzyplugh");
    CHECK(hits.empty());
}

static void test_title_beats_keyword() {
    const auto hits = cat::search("theme");
    CHECK(!hits.empty());
    if (!hits.empty()) {
        CHECK(hits[0].row != nullptr && std::string_view(hits[0].row->id) == "palette");
        CHECK(hits[0].field == cat::MatchField::Title);
    }
    bool sawPalette = false;
    for (const auto& h : hits)
        if (h.row != nullptr && std::string_view(h.row->id) == "palette") sawPalette = true;
    CHECK(sawPalette);
    for (size_t i = 1; i < hits.size(); ++i)
        CHECK(hits[i].score <= hits[i - 1].score);
}

static void test_a_prefix_outranks_a_substring() {
    const auto hits = cat::search("them");
    CHECK(!hits.empty());
    if (!hits.empty()) {
        CHECK(hits[0].row != nullptr);
    }
}

static void test_a_keyword_finds_a_row_whose_title_lacks_the_word() {
    const auto hits = cat::search("dark");
    CHECK(!hits.empty());
    if (!hits.empty()) {
        CHECK(hits[0].row != nullptr && std::string_view(hits[0].row->id) == "palette");
        CHECK(hits[0].field == cat::MatchField::Keyword);
    }
    const auto dnd = cat::search("dnd");
    CHECK(!dnd.empty());
    if (!dnd.empty())
        CHECK(dnd[0].row != nullptr && std::string_view(dnd[0].row->id) == "quiet_hours");
}

static void test_search_is_case_and_space_insensitive() {
    const auto a = cat::search("THEME");
    const auto b = cat::search("  theme  ");
    const auto c = cat::search("Theme");
    CHECK(a.size() == b.size());
    CHECK(b.size() == c.size());
    if (!a.empty() && !b.empty() && !c.empty()) {
        CHECK(std::string_view(a[0].id()) == "palette");
        CHECK(std::string_view(b[0].id()) == "palette");
        CHECK(std::string_view(c[0].id()) == "palette");
    }
}

static void test_a_pane_name_finds_its_rows() {
    const auto hits = cat::search("storage");
    CHECK(!hits.empty());
    bool allStorage = !hits.empty();
    for (const auto& h : hits)
        if (h.pane() != Pane::Storage) allStorage = false;
    CHECK(allStorage);
}

static void test_ties_keep_catalogue_order() {
    const auto hits = cat::search("colour");
    CHECK(hits.size() >= 2);
    for (size_t i = 1; i < hits.size(); ++i) {
        CHECK(hits[i].score <= hits[i - 1].score);
        if (hits[i].score == hits[i - 1].score) {
            size_t prev = 0, cur = 0;
            for (size_t k = 0; k < cat::kRows.size(); ++k) {
                if (&cat::kRows[k] == hits[i - 1].row) prev = k;
                if (&cat::kRows[k] == hits[i].row) cur = k;
            }
            if (hits[i - 1].row != nullptr && hits[i].row != nullptr)
                CHECK(prev < cur);
        }
    }
}

static void test_tab_walks_search_then_nav_then_content() {
    Stops s;
    s.content = 3;
    Focus f{Zone::Search, 0};
    f = cat::focus_next(f, s);
    CHECK(f == (Focus{Zone::Nav, 0}));
    for (int i = 1; i < static_cast<int>(cat::listed_count()); ++i) {
        f = cat::focus_next(f, s);
        CHECK(f == (Focus{Zone::Nav, i}));
    }
    f = cat::focus_next(f, s);
    CHECK(f == (Focus{Zone::Content, 0}));
    f = cat::focus_next(f, s);
    f = cat::focus_next(f, s);
    CHECK(f == (Focus{Zone::Content, 2}));
    f = cat::focus_next(f, s);
    CHECK(f == (Focus{Zone::Search, 0}));
}

static void test_shift_tab_is_the_exact_inverse() {
    Stops s;
    s.content = 3;
    Focus f{Zone::Search, 0};
    for (int i = 0; i < 40; ++i) {
        const Focus forward = cat::focus_next(f, s);
        const Focus back = cat::focus_prev(forward, s);
        CHECK(back == f);
        f = forward;
    }
}

static void test_an_empty_content_zone_is_skipped() {
    Stops s;
    s.content = 0;
    Focus f{Zone::Nav, static_cast<int>(cat::listed_count()) - 1};
    f = cat::focus_next(f, s);
    CHECK(f == (Focus{Zone::Search, 0}));
    f = cat::focus_prev(f, s);
    CHECK(f == (Focus{Zone::Nav, static_cast<int>(cat::listed_count()) - 1}));
}

static void test_search_results_replace_the_nav_zone() {
    Stops s;
    s.searching = true;
    s.results = 2;
    s.content = 5;  // ignored while searching
    CHECK(s.nav_stops() == 2);
    CHECK(s.content_stops() == 0);
    Focus f{Zone::Search, 0};
    f = cat::focus_next(f, s);
    CHECK(f == (Focus{Zone::Nav, 0}));
    f = cat::focus_next(f, s);
    CHECK(f == (Focus{Zone::Nav, 1}));
    f = cat::focus_next(f, s);
    CHECK(f == (Focus{Zone::Search, 0}));
}

static void test_a_zero_result_search_keeps_focus_in_the_field() {
    Stops s;
    s.searching = true;
    s.results = 0;
    s.content = 5;
    Focus f{Zone::Search, 0};
    CHECK(cat::focus_next(f, s) == (Focus{Zone::Search, 0}));
    CHECK(cat::focus_prev(f, s) == (Focus{Zone::Search, 0}));
    CHECK(cat::clamp_focus(Focus{Zone::Content, 3}, s) ==
          (Focus{Zone::Search, 0}));
    CHECK(cat::clamp_focus(Focus{Zone::Nav, 1}, s) == (Focus{Zone::Search, 0}));
}

static void test_arrows_clamp_where_tab_wraps() {
    Stops s;
    s.content = 3;
    Focus top{Zone::Nav, 0};
    CHECK(cat::focus_step_in_zone(top, s, -1) == top);
    Focus bottom{Zone::Nav, static_cast<int>(cat::listed_count()) - 1};
    CHECK(cat::focus_step_in_zone(bottom, s, +1) == bottom);
    CHECK(cat::focus_step_in_zone(top, s, +1) == (Focus{Zone::Nav, 1}));
    Focus field{Zone::Search, 0};
    CHECK(cat::focus_step_in_zone(field, s, +1) == field);
}

static void test_focus_survives_a_pane_switch_to_a_smaller_pane() {
    Stops big;
    big.content = 6;
    Focus deep{Zone::Content, 5};
    CHECK(cat::clamp_focus(deep, big) == deep);
    Stops small;
    small.content = 2;
    CHECK(cat::clamp_focus(deep, small) == (Focus{Zone::Content, 1}));
}

static void test_reveal_centres_a_row_and_clamps_at_the_top() {
    CHECK(cat::reveal_offset(195.0f, 195.0f, 52.0f, 312.0f, 0.0f) == 0.0f);
    CHECK(cat::reveal_offset(615.0f, 195.0f, 52.0f, 312.0f, 0.0f) == 290.0f);
    CHECK(cat::reveal_offset(300.0f, 195.0f, 52.0f, 312.0f, 100.0f) == 75.0f);
    CHECK(cat::reveal_offset(195.0f, 195.0f, 400.0f, 312.0f, 0.0f) == 44.0f);
}

static void test_labs_hides_what_does_not_exist() {
    namespace ex = hanabi::experiments;
    // Four live switches, each with a feature that obeys it.
    const auto switches = ex::switches_in(ex::Place::Labs);
    CHECK(switches.size() == 4);
    CHECK(std::string_view(switches[0]->key) == "sendChords");
    CHECK(std::string_view(switches[1]->key) == "nodePickerKinds");
    CHECK(std::string_view(switches[2]->key) == "elementTableTools");
    CHECK(std::string_view(switches[3]->key) == "pinchPaneZoom");
    // A pinch nobody has configured still zooms; the row is there to turn
    // it off, and a stored off does.
    CHECK(ex::effective(*ex::find("pinchPaneZoom"), std::nullopt));
    CHECK(!ex::effective(*ex::find("pinchPaneZoom"), false));
    CHECK(ex::switches_in(ex::Place::Debug).empty());
    // Node kinds kept the key and the on default they were registered with,
    // because the picker was already showing them. Table tools start off.
    CHECK(ex::effective(*ex::find("nodePickerKinds"), std::nullopt));
    CHECK(!ex::effective(*ex::find("nodePickerKinds"), false));
    CHECK(!ex::effective(*ex::find("elementTableTools"), std::nullopt));
    CHECK(ex::effective(*ex::find("elementTableTools"), true));
    // The rest of the defaults-on four are registered with their keys and
    // defaults, and none of them can turn a missing surface on.
    for (const char* key : {"threadShaders", "managedUpdateRestart",
                            "localTerminal"}) {
        const ex::Case* c = ex::find(key);
        CHECK(c != nullptr && c->defaultOn);
        CHECK(!ex::effective(*c, true));
        CHECK(!ex::drawn_as_switch(*c, ex::Place::Labs));
    }
    CHECK(!ex::effective(*ex::find("sendChords"), std::nullopt));
    CHECK(ex::effective(*ex::find("sendChords"), true));

    // The web owns two, and both answers are needed: offered, and switched.
    CHECK(ex::web_cases().size() == 2);
    const auto catalog = api::web_experiments::parse_catalog(
        R"({"experiments":[{"slug":"show-qr-code","href":"/?settings=experiments&experiment=show-qr-code"},{"slug":"x","href":"//evil.example/x"},{"nope":1}]})");
    CHECK(catalog.has_value() && catalog->offered.size() == 2);
    CHECK(catalog->cardPaths.count("x") == 0);  // another origin wearing a path
    CHECK(!api::web_experiments::parse_catalog("<html>").has_value());
    const auto stored = api::web_experiments::stored_switches(api::synced::json::parse(
        R"({"gateOverrides":{"show-qr-code":true,"briefing":1,"other":"true"}})"));
    CHECK(stored.size() == 1 && stored.at("show-qr-code"));
    ex::WebState web;
    CHECK(!web.supported("show-qr-code").has_value());  // unread is unknown
    web.reading = ex::Reading::Read;
    web.offered = catalog->offered;
    web.stored = stored;
    CHECK(web.is_on("show-qr-code"));
    CHECK(!web.is_on("briefing"));  // not offered, whatever was stored
}

static void test_open_in_web_says_only_what_this_endpoint_can_do() {
    namespace web = hanabi::web_capabilities;
    const auto live = web::rows({true, false});
    const auto local = web::rows({false, false});
    const auto mock = web::rows({true, true});
    CHECK(live[0].where == "Hanabi and web");
    CHECK(local[0].where == "Hanabi only");
    // A configured address doesn't put sample threads on a server.
    CHECK(mock[0].where == "Hanabi only");
    CHECK(mock[0].detail.find("don't exist") != std::string::npos);
    // Local things stay local whatever the address says.
    for (const auto& rows : {live, local, mock})
        for (std::size_t i = 3; i < rows.size(); ++i)
            CHECK(rows[i].where == "Hanabi only");
    CHECK(web::has_web_address("https://example.com/app"));
    CHECK(!web::has_web_address(""));
    CHECK(!web::has_web_address("https://"));
}

int main() {
    std::printf("== settings catalogue ==\n");
    test_open_in_web_says_only_what_this_endpoint_can_do();
    test_every_row_lands_in_a_pane_that_exists();
    test_row_ids_are_unique();
    test_pane_slugs_are_unique_and_resolvable();
    test_pane_list_is_grouped();
    test_every_pane_has_a_row_unless_it_says_otherwise();
    test_rows_in_returns_catalogue_order();
    test_gaps_admit_what_is_missing();
    test_labs_hides_what_does_not_exist();
    test_every_origin_says_something();
    test_account_rows_are_the_synced_ones();

    test_empty_query_is_not_a_query();
    test_a_query_that_matches_nothing_returns_nothing();
    test_title_beats_keyword();
    test_a_prefix_outranks_a_substring();
    test_a_keyword_finds_a_row_whose_title_lacks_the_word();
    test_search_is_case_and_space_insensitive();
    test_a_pane_name_finds_its_rows();
    test_ties_keep_catalogue_order();

    test_tab_walks_search_then_nav_then_content();
    test_shift_tab_is_the_exact_inverse();
    test_an_empty_content_zone_is_skipped();
    test_search_results_replace_the_nav_zone();
    test_a_zero_result_search_keeps_focus_in_the_field();
    test_arrows_clamp_where_tab_wraps();
    test_focus_survives_a_pane_switch_to_a_smaller_pane();
    test_reveal_centres_a_row_and_clamps_at_the_top();

    if (g_failures != 0) {
        std::printf("FAILED (%d of %d checks)\n", g_failures, g_checks);
        return 1;
    }
    if (g_checks == 0) {
        std::printf("FAILED (no checks ran)\n");
        return 1;
    }
    std::printf("OK (%d checks)\n", g_checks);
    return 0;
}
