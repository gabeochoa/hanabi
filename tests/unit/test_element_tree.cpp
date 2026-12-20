#include <cstdio>
#include <cstdlib>
#include <string>

#include "../../src/api/element_events.h"
#include "../../src/api/element_ladder.h"
#include "../../src/api/element_row_fill.h"
#include "../../src/api/element_time.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)
#define CHECK_EQ(a, b)                                                  \
    do {                                                                \
        const auto va = (a);                                            \
        const auto vb = (b);                                            \
        if (!(va == vb)) {                                              \
            std::printf("FAIL: %s == %s (got '%s', line %d)\n", #a, #b, \
                        std::string(va).c_str(), __LINE__);             \
            ++failures;                                                 \
        }                                                               \
    } while (0)

namespace el = api::elements;
using nlohmann::json;

static el::Node tree_of(const char* text) {
    auto n = el::tree_from_string(text);
    CHECK(n.has_value());
    return n ? *n : el::Node{};
}

static void test_the_tree_keeps_every_annotation() {
    std::printf("test_the_tree_keeps_every_annotation\n");
    const el::Node n = tree_of(R"({
      "t":"acme/Board","i":"board","p":{"title":"Queue"},"o":"Queue","a":true,"lp":true,
      "l":{"t":"std/Card","p":{"title":"Queue"},"o":"Queue","c":[
        {"t":"std/Children"},
        {"t":"std/Actions","a":true,"p":{"buttons":[{"id":"go","label":"Go"}]},
         "b":{"go":{"i":"board","e":"start","p":{"n":1}}}}]},
      "c":[{"t":"std/Text","o":"three left","c":["three left"]}, 42, {"no":"type"}]
    })");
    CHECK(n.type == "acme/Board" && n.instance == "board" && n.control);
    CHECK(n.layout_partial && n.own && *n.own == "Queue");
    CHECK(n.layout && n.layout->children.size() == 2);
    CHECK(n.children.size() == 3);
    CHECK(n.children[1].unreadable && n.children[2].unreadable);
    CHECK(el::annotated(n));
    CHECK(!el::annotated(
        tree_of(R"({"t":"std/Card","c":[{"t":"std/Text","c":["hi"]}]})")));
    // A root that is not a node, junk, and an oversized tree all read as none.
    CHECK(!el::tree_from_string(R"({"kind":"table"})"));
    CHECK(!el::tree_from_string("not json"));
    CHECK(!el::tree_from_string(std::string(el::kTreeMaxBytes + 1, 'x')));
    CHECK(el::tree_bytes(json{{"kind", "table"}}).empty());
    // Depth caps: a child past the cap is unreadable, never a crash.
    json deep{{"t", "std/Stack"}};
    json* at = &deep;
    for (int i = 0; i < 40; ++i) {
        (*at)["c"] = json::array({json{{"t", "std/Stack"}}});
        at = &(*at)["c"][0];
    }
    const auto capped = el::node_from_json(deep);
    CHECK(capped.has_value());
}

static void test_the_ladder_plans_piece_by_piece() {
    std::printf("test_the_ladder_plans_piece_by_piece\n");
    // A normal card: containers and pieces native, nothing fallen, no door.
    const auto card = el::plan_card(
        tree_of(R"({"t":"std/Card","o":"Rollout","p":{"title":"Rollout"},"c":[
      {"t":"std/Progress","o":"Phase 3 of 3: 80%","p":{"value":80,"label":"Phase 3 of 3"}},
      {"t":"std/Table","o":"Stage","p":{"cols":["Stage"],"rows":[["canary"]]}},
      {"t":"std/Actions","i":"r.acts","a":true,"o":"[Retry]","p":{"buttons":[{"id":"retry","label":"Retry"}]}}
    ]})"),
        "rollout", {true, true});
    CHECK(card.root.rung == el::Rung::Native);
    CHECK(card.root.children.size() == 3);
    CHECK(!card.door);
    CHECK(card.root.node.instance == "rollout");
    // An unknown kind draws its filled layout, children at the mark, and a
    // partial layout asks for the web.
    const auto board = el::plan_card(tree_of(R"({
      "t":"acme/Board","i":"board","o":"Queue","a":true,"lp":true,
      "l":{"t":"std/Card","p":{"title":"Queue"},"o":"Queue","c":[
        {"t":"std/Children"},
        {"t":"std/Actions","a":true,"p":{"buttons":[{"id":"go","label":"Go"}]},
         "b":{"go":{"i":"board","e":"start","p":{}}}}]},
      "c":[{"t":"std/Text","o":"three left","c":["three left"]}]})"),
                                     "board", {true, true});
    CHECK(board.root.rung == el::Rung::Layout);
    CHECK(board.door && board.door_answers);
    CHECK(board.root.children.size() == 1);
    const el::Planned& layout = board.root.children[0];
    CHECK(layout.children.size() == 2);
    CHECK(layout.children[0].children.size() ==
          1);  // the real child, at the mark
    CHECK(layout.children[1].rung ==
          el::Rung::Native);  // the bound button sends
    // No layout: own text, with the children still climbing.
    const auto fallen =
        el::plan_card(tree_of(R"({"t":"acme/Thing","o":"A thing","c":[
      {"t":"std/Table","o":"T","p":{"cols":["A"],"rows":[[1]]}}]})"),
                      "x", {true, true});
    CHECK(fallen.root.rung == el::Rung::Text);
    CHECK(fallen.root.children[0].rung == el::Rung::Native);
    CHECK(fallen.door && !fallen.door_answers);
    // A control that cannot name an instance drops whole; a table with row
    // buttons keeps its data and falls as a control.
    const auto nameless = el::plan_card(tree_of(R"({"t":"std/Card","o":"C","c":[
      {"t":"std/Actions","a":true,"o":"[Go]","p":{"buttons":[{"id":"go","label":"Go"}]}},
      {"t":"std/Table","o":"T","a":true,"p":{"cols":["A"],"rows":[[1]],
        "rowAction":{"id":"open","label":"Open"}}}]})"),
                                        "x", {true, true});
    CHECK(nameless.root.children[0].rung == el::Rung::Text);
    CHECK(nameless.root.children[1].rung == el::Rung::Native);
    CHECK(nameless.root.children[1].fallen_control);
    CHECK(nameless.door_answers);
    // A link-only row needs no instance.
    const auto links = el::plan_card(tree_of(R"({"t":"std/Card","o":"C","c":[
      {"t":"std/Actions","o":"[Open]","p":{"buttons":[{"id":"o","label":"Open","href":"https://www.internalfb.com/"}]}}]})"),
                                     "x", {true, true});
    CHECK(links.root.children[0].rung == el::Rung::Native);
    // An excepted prop climbs; rows and encoding stay native.
    const auto spec = el::plan_card(
        tree_of(R"({"t":"std/Chart","o":"Chart","p":{"spec":{}}})"), "x",
        {true, true});
    CHECK(spec.root.rung == el::Rung::Text);
    const auto rows = el::plan_card(
        tree_of(
            R"({"t":"std/Chart","o":"Chart","p":{"kind":"bar","rows":[],"encoding":{"x":"a","y":"b"}}})"),
        "x", {true, true});
    CHECK(rows.root.rung == el::Rung::Native);
    // A live Query without broker reach shows its text.
    const auto live = el::plan_card(
        tree_of(
            R"({"t":"std/Query","o":"Live rows","p":{"declared":"x.y","each":"rows","key":"id"}})"),
        "x", {false, false});
    CHECK(live.root.rung == el::Rung::Text && live.door);
    // The log names kinds and rungs, never content.
    CHECK(el::rung_log(card).find("Rollout") == std::string::npos);
    CHECK(el::rung_log(card).find("std/Card=1/0/0") != std::string::npos);
}

static void test_except_paths_and_doors() {
    std::printf("test_except_paths_and_doors\n");
    const json p = json::parse(
        R"({"kind":"donut","n":null,"series":[{"name":"a"},{"axis":"right"}],
      "fields":[{"options":[{"id":"a"},{"icon":"star"}]}],"band":{"series":"p50"},"align":["left","right"]})");
    CHECK(el::except_matches(
        p, {"kind", std::vector<json>{json("donut"), json("box")}}));
    CHECK(!el::except_matches(p, {"kind", std::vector<json>{json("bar")}}));
    CHECK(!el::except_matches(p, {"n", std::nullopt}));
    CHECK(!el::except_matches(p, {"missing", std::nullopt}));
    CHECK(el::except_matches(
        p, {"series[].axis", std::vector<json>{json("right")}}));
    CHECK(el::except_matches(p, {"fields[].options[].icon", std::nullopt}));
    CHECK(el::except_matches(p, {"band.series", std::nullopt}));
    CHECK(el::except_matches(p, {"align[]", std::vector<json>{json("right")}}));
    CHECK(!el::except_matches(p, {"series.axis", std::nullopt}));
    const std::string page = "https://agentcloud.internalmeta.com/abc";
    CHECK_EQ(el::door_url("pinned", "rollout", page,
                          "https://artifacts.internalmeta.com/a/1"),
             page + "?dock=element:rollout");
    CHECK_EQ(el::door_url("artifact", "r", page,
                          "https://artifacts.internalmeta.com/a/1"),
             std::string("https://artifacts.internalmeta.com/a/1"));
    CHECK_EQ(el::door_url("artifact", "r", page, "https://example.com/a/1"),
             page);
    CHECK_EQ(el::door_url("inline", "r", page, ""), page);
    CHECK(std::string(el::door_label(true)) == "Answer in web");
    CHECK(std::string(el::door_label(false)) == "Open in web");
    CHECK_EQ(el::caption("std/Card", "harvest"),
             std::string("[Card \xc2\xb7 harvest]"));
    CHECK_EQ(el::caption("acme/Widget", "gadget"),
             std::string("[Acme.Widget \xc2\xb7 gadget]"));
    CHECK_EQ(el::caption("std/Table", ""), std::string("[Table]"));
}

static void test_clamping_and_links() {
    std::printf("test_clamping_and_links\n");
    CHECK(el::clamp_int(json(1e19), 1, 10, 5) == 10);
    CHECK(el::clamp_int(json(-1e19), 1, 10, 5) == 1);
    CHECK(el::clamp_int(json(3.9), 1, 10, 5) == 3);
    CHECK(el::clamp_int(json("7"), 1, 10, 5) == 7);
    CHECK(el::clamp_int(json("junk"), 1, 10, 5) == 5);
    CHECK(el::clamp_int(json(nullptr), 1, 10, 5) == 5);
    CHECK(el::clamp_double(json(250), 0, 100, 0) == 100);
    CHECK(el::truncate_utf8("\xc3\xa9\xc3\xa9", 3) == "\xc3\xa9");
    CHECK(el::href_ok("https://www.internalfb.com/x"));
    CHECK(el::href_ok("/api/thing"));
    CHECK(el::href_ok("?dock=artifact:art-1"));
    CHECK(!el::href_ok("javascript:alert(1)"));
    CHECK(!el::href_ok("http://example.com/"));
    CHECK(!el::href_ok("//example.com/"));
    CHECK(!el::href_ok("/\\example.com"));
    CHECK(!el::href_ok("?dock=a&b=c"));
    CHECK_EQ(el::resolve_href("/x", "https://a.internalmeta.com",
                              "https://a.internalmeta.com/s"),
             std::string("https://a.internalmeta.com/x"));
    CHECK_EQ(el::resolve_href("?dock=artifact:1", "https://a", "https://a/s"),
             std::string("https://a/s?dock=artifact:1"));
}

static void test_time_tokens() {
    std::printf("test_time_tokens\n");
    namespace t = el::time;
    ::setenv("TZ", "America/New_York", 1);
    ::tzset();
    // Noon in New York on Friday, Oct 2 2026.
    const std::int64_t now = 1790956800;
    const auto show = [](const char* instant, const char* format) {
        const auto in = t::parse_instant(instant);
        return in ? t::format_instant(*in, format, now) : std::string("<none>");
    };
    CHECK_EQ(show("2026-10-02T14:05:07Z", "datetime"),
             std::string("today at 10:05 AM"));
    CHECK_EQ(show("2026-10-02T14:05:07Z", "date"),
             std::string("October 2, 2026"));
    CHECK_EQ(show("2026-10-02T14:05:07Z", "date_short"),
             std::string("Oct 2, 2026"));
    CHECK_EQ(show("2026-10-02T14:05:07Z", "date_long"),
             std::string("Friday, October 2, 2026"));
    CHECK_EQ(show("2026-10-02T14:05:07Z", "date_num"),
             std::string("2026-10-02"));
    CHECK_EQ(show("2026-10-02T14:05:07Z", "date_pretty"), std::string("today"));
    CHECK_EQ(show("2026-10-02T14:05:07Z", "time_secs"),
             std::string("10:05:07 AM"));
    CHECK_EQ(show("2026-10-02T14:05:07Z", "ago"), std::string("1 hour ago"));
    CHECK_EQ(show("2026-10-02T03:00:00Z", "date_pretty"),
             std::string("yesterday"));
    CHECK_EQ(show("2026-10-03T12:00:00Z", "date_short_pretty"),
             std::string("tomorrow"));
    CHECK_EQ(show("2026-09-30T12:00:00Z", "datetime"),
             std::string("Sep 30, 2026 at 8:00 AM"));
    CHECK_EQ(show("2026-10-05", "date_short"), std::string("Oct 5, 2026"));
    CHECK_EQ(show("2026-10-02", "ago"), std::string("today"));
    CHECK_EQ(show("2026-10-05", "ago"), std::string("in 3 days"));
    CHECK_EQ(show("2026-10-05", "time"), std::string("12:00 AM"));
    // DST: the autumn hour happens twice, the spring hour never does.
    CHECK_EQ(show("2026-11-01T05:30:00Z", "time"), std::string("1:30 AM"));
    CHECK_EQ(show("2026-11-01T06:30:00Z", "time"), std::string("1:30 AM"));
    CHECK_EQ(show("2026-03-08T07:00:00Z", "time"), std::string("3:00 AM"));
    const auto ago = [](std::int64_t secs) {
        return t::format_instant(t::Instant{false, now - secs, 1970, 1, 1},
                                 "ago", now);
    };
    CHECK_EQ(ago(0), std::string("now"));
    CHECK_EQ(ago(59), std::string("now"));
    CHECK_EQ(ago(60), std::string("1 minute ago"));
    CHECK_EQ(ago(3599), std::string("59 minutes ago"));
    CHECK_EQ(ago(86399), std::string("23 hours ago"));
    CHECK_EQ(ago(86400), std::string("yesterday"));
    CHECK_EQ(ago(6 * 86400), std::string("6 days ago"));
    CHECK_EQ(ago(7 * 86400), std::string("1 week ago"));
    CHECK_EQ(ago(29 * 86400), std::string("4 weeks ago"));
    CHECK_EQ(ago(30 * 86400), std::string("1 month ago"));
    CHECK_EQ(ago(364 * 86400), std::string("12 months ago"));
    CHECK_EQ(ago(365 * 86400), std::string("1 year ago"));
    CHECK_EQ(ago(-3 * 3600), std::string("in 3 hours"));
    CHECK_EQ(ago(-86400), std::string("tomorrow"));
    // Grammar: what does not parse stays text.
    for (const char* bad :
         {"2026-13-01", "2026-02-29", "0000-01-01", "2026-10-2",
          "2026-10-02T24:00:00Z", "2026-10-02T14:05:00", "2026-10-02t14:05:00z",
          "2026-10-02T14:05:00+24:00", "1790950203000", "-1", "now", ""})
        CHECK(!t::parse_instant(bad));
    CHECK(t::parse_instant("2024-02-29"));
    CHECK(t::parse_instant("2026-10-02T10:05:00-04:00")->unix ==
          t::parse_instant("2026-10-02T14:05:00Z")->unix);
    CHECK_EQ(
        t::format_tokens(
            "Landed {time:2026-10-02T14:05:00Z|time}, {time:now|ago} {x}", now),
        std::string("Landed 10:05 AM, {time:now|ago} {x}"));
    CHECK_EQ(t::format_tokens("{time:{row.created}|ago}", now),
             std::string("{time:{row.created}|ago}"));
    CHECK(t::token_moment("{time:1790950203}").value_or(0) == 1790950203);
    CHECK(!t::token_moment("at {time:1790950203}"));
    CHECK_EQ(t::duration_text(480), std::string("480 ms"));
    CHECK_EQ(t::duration_text(3200), std::string("3.2 s"));
    CHECK_EQ(t::duration_text(245000), std::string("4m 05s"));
    CHECK_EQ(t::duration_text(3720000), std::string("1h 02m"));
    CHECK_EQ(t::duration_text(183600000), std::string("2d 3h"));
    CHECK_EQ(t::elapsed_text(100, 100 + 252), std::string("4:12"));
    CHECK_EQ(t::elapsed_text(100, 100 + 3725), std::string("1:02:05"));
    CHECK_EQ(t::elapsed_text(200, 100), std::string("0:00"));
    CHECK_EQ(t::step_time_text("14:00", now), std::string("2:00 PM"));
    CHECK_EQ(t::step_time_text("2026-11-07", now), std::string("Nov 7"));
    CHECK_EQ(t::step_time_text("2026-10-02T14:00", now),
             std::string("2:00 PM"));
}

static void test_plans_cache_by_revision() {
    std::printf("test_plans_cache_by_revision\n");
    el::PlanCache cache;
    const std::string bytes = R"({"t":"std/Card","o":"C"})";
    const auto a = cache.plan("s", "x", 1, bytes, {true, true});
    const auto b = cache.plan("s", "x", 1, bytes, {true, true});
    const auto c = cache.plan("s", "x", 2, bytes, {true, true});
    const auto d = cache.plan("other", "x", 1, bytes, {true, true});
    CHECK(a && a == b && a != c && a != d);
    CHECK(!cache.plan("s", "x", 1, "junk", {true, true}));
}

static void test_a_press_settles_three_ways() {
    std::printf("test_a_press_settles_three_ways\n");
    el::Sends sends;
    const el::Tap retry{"card/acts",           "acts", "click",
                        json{{"id", "retry"}}, 2,      "k1"};
    CHECK(sends.begin(retry, 1000));
    CHECK(!sends.begin(retry, 1100));  // one press per revision
    CHECK(el::press_words(sends.state("card/acts", 2)).find("Sending") == 0);
    CHECK(sends.settle_key("k1"));
    CHECK(el::press_words(sends.state("card/acts", 2)) == "Sent to the agent.");
    CHECK(sends.state("card/acts", 3).state ==
          el::PressState::Idle);  // a re-emit revives it
    // A refusal names no key, so it goes to the oldest waiting send.
    CHECK(sends.begin({"a", "a", "click", json::object(), 1, "k2"}, 2000));
    CHECK(sends.begin({"b", "b", "click", json::object(), 1, "k3"}, 2100));
    CHECK(sends.refuse_oldest(
        el::refusal_reason("element event rejected: no such button")));
    CHECK(sends.state("a", 1).state == el::PressState::Failed);
    CHECK(sends.state("a", 1).reason == "no such button");
    CHECK(sends.state("b", 1).state == el::PressState::Sending);
    // The snapshot's keys settle what landed while the connection was away.
    sends.settle_input_keys({"k3"});
    CHECK(sends.state("b", 1).state == el::PressState::Sent);
    // Twenty seconds without an echo is unconfirmed.
    CHECK(sends.begin({"c", "c", "click", json::object(), 1, "k4"}, 0));
    CHECK(!sends.expire(19999));
    CHECK(sends.expire(20000));
    CHECK(sends.state("c", 1).reason == el::kUnconfirmed);
    // An over-large payload refuses locally, before the socket.
    el::Tap big{"d", "d", "submit", json{{"values", std::string(20000, 'x')}},
                1,   "k5"};
    CHECK(!sends.begin(big, 0));
    CHECK(sends.state("d", 1).state == el::PressState::Failed);
    // Seeded sends answer their revision only.
    sends.seed({{"acts", "click", "retry", 2}});
    CHECK(sends.seeded_sent("acts", "click", "retry", 2));
    CHECK(!sends.seeded_sent("acts", "click", "retry", 3));
    CHECK(!sends.seeded_sent("acts", "click", "skip", 2));
    const auto cmd = el::input_command(retry);
    CHECK(cmd["cmd"] == "input" && cmd["text"] == "" &&
          cmd["idempotency_key"] == "k1");
    CHECK(cmd["metadata"]["element_event"]["revision_seen"] == 2);
    CHECK(cmd["metadata"]["element_event"]["payload"]["id"] == "retry");
}

static void test_live_rows_fill_their_template() {
    std::printf("test_live_rows_fill_their_template\n");
    const el::Node q = tree_of(
        R"({"t":"std/Query","o":"Live","p":{"declared":"design_review.queue",
      "each":"diffs","key":"id","patch":[{"id":"D2","done":true}]},"c":[
      {"t":"std/Card","o":"{row.title}","p":{"title":"{row.title}","tag":"{row.state}"},"c":[
        {"t":"std/Markdown","c":["{row.summary|No summary.}"]},
        {"t":"std/Progress","p":{"value":"{row.pct}"}},
        {"t":"std/Chart","p":{"kind":"bar","bind":{"rows":"row.nodes"}}},
        {"t":"std/Query","p":{"declared":"x.y","each":"rows","key":"id"},"c":[
          {"t":"std/Text","c":["{row.inner}"]}]}]}]})");
    const auto source = el::broker::query_source(q);
    CHECK(source.request && source.request->query_id == "design_review.queue");
    CHECK(!source.request->agent_written);
    const json result = json::parse(R"({"diffs":[
      {"id":"D1","title":"First","state":"open","pct":40,"nodes":[{"a":1}]},
      {"id":"D2","title":"Second","state":"done","summary":"Landed."}]})");
    const auto rows = el::rows::rows_of(result, q);
    CHECK(rows.size() == 2);
    CHECK(rows[1]["done"] == true);
    const el::Node filled = el::rows::fill_node(*q.children[0].node, rows[0]);
    CHECK(el::prop_string(filled, "title") == "First");
    CHECK(el::text_children(*filled.children[0].node) == "No summary.");
    CHECK(el::prop(*filled.children[1].node, "value") == 40);
    CHECK(el::prop(*filled.children[2].node, "rows").is_array());
    // A nested Query keeps its own template.
    CHECK(el::text_children(*filled.children[3].node->children[0].node) ==
          "{row.inner}");
    // Caps, retries and held answers.
    json many{{"rows", json::array()}};
    for (int i = 0; i < 250; ++i) many["rows"].push_back({{"id", i}});
    const el::Node big = tree_of(
        R"({"t":"std/Query","p":{"declared":"x","each":"rows","key":"id"}})");
    CHECK(el::rows::rows_of(many, big).size() == 200);
    CHECK(el::broker::parse_answer(200, R"({"result":{"a":1}})").ok);
    CHECK(el::broker::retry_delay_ms(el::broker::parse_answer(502, "{}"), 1) ==
          400);
    CHECK(el::broker::retry_delay_ms(el::broker::parse_answer(502, "{}"), 2) ==
          1200);
    CHECK(!el::broker::retry_delay_ms(el::broker::parse_answer(502, "{}"), 3));
    CHECK(el::broker::retry_delay_ms(el::broker::parse_answer(504, "{}"), 1) ==
          1200);
    CHECK(!el::broker::retry_delay_ms(
        el::broker::parse_answer(400, R"({"error":"no"})"), 1));
    el::broker::Cache cache;
    const el::broker::Request r{"meta.diff", json{{"id", "D1"}}, 30000, false};
    cache.hold(r, el::broker::parse_answer(200, R"({"result":{"title":"T"}})"),
               1000);
    CHECK(cache.held(r, 2000));
    CHECK(!cache.held(r, 99000));
    CHECK(cache.last_good(r));  // a failed refresh keeps the rows
    cache.hold(r, el::broker::parse_answer(502, "{}"), 99000);
    CHECK(cache.last_good(r)->at("title") == "T");
    const auto meta = el::broker::meta_request(
        tree_of(R"({"t":"meta/Person","p":{"unixname":"ada"}})"));
    CHECK(meta && meta->ttl_ms == 300000);
    CHECK(!el::broker::meta_request(
        tree_of(R"({"t":"meta/Diff","p":{"id":"D1","live":false}})")));
    CHECK(el::broker::artifact_id_of(
              "https://artifacts.internalmeta.com/a/123?v=2") == "123");
}

int main() {
    test_the_tree_keeps_every_annotation();
    test_the_ladder_plans_piece_by_piece();
    test_except_paths_and_doors();
    test_clamping_and_links();
    test_time_tokens();
    test_plans_cache_by_revision();
    test_a_press_settles_three_ways();
    test_live_rows_fill_their_template();
    if (failures == 0) std::printf("OK\n");
    return failures ? 1 : 0;
}
