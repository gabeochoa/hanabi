#include <cstdio>
#include <string>

#include "../../src/search/message_index.h"
#include "../../src/search/suggestions.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace hs = hanabi::search;
namespace sq = hanabi::sidebar_query;

int main() {
    const std::int64_t now = 1791474600;
    hs::MessageIndex index;
    index.put("a", {
        {hs::LineKind::You, "please check the harbor lights", "m1"},
        {hs::LineKind::Tool, "bash grep zanzibar https://example.invalid/D1234567", "m2"},
        {hs::LineKind::Agent, "the harbor is quiet now", "m3"},
        {hs::LineKind::Status, "blocked on review", "m4"},
    });
    index.put("b", {{hs::LineKind::Preview, "harbor preview only", ""}});

    // Terms AND across the session, the last one prefix-matching only
    // while the caret still grows it.
    CHECK(index.matches("a", sq::parse("harbor lig", now)));
    CHECK(!index.matches("a", sq::parse("harbor lig ", now)));
    CHECK(index.matches("a", sq::parse("zanzibar harbor", now)));
    CHECK(!index.matches("a", sq::parse("harbor absent", now)));
    CHECK(index.matches("a", sq::parse("h", now)));  // trailing one letter

    // The honesty rule: a tool-only hit quotes a tool line find cannot
    // paint, and says so; prose is paintable.
    const auto tool = index.snippet("a", sq::parse("zanzibar", now));
    CHECK(tool && tool->kind == hs::LineKind::Tool && !tool->paintable_line());
    CHECK(tool && hs::line_chip(tool->kind) == "tool");
    const auto prose = index.snippet("a", sq::parse("harbor lights", now));
    CHECK(prose && prose->paintable_line() && prose->kind == hs::LineKind::You);
    // The newest whole-query line beats an older anchor; a preview loses
    // to any real line.
    const auto newest = index.snippet("a", sq::parse("harbor", now));
    CHECK(newest && newest->kind == hs::LineKind::Agent);
    CHECK(newest && newest->more == 1);

    // Link facts come from the lines themselves.
    const hs::IndexDoc* doc = index.doc("a");
    CHECK(doc && doc->has_link && doc->has_diff && doc->has_status && doc->content);
    CHECK(index.doc("b") && !index.doc("b")->content);
    CHECK(index.content_docs() == 1);

    // Title admission and the four tiers belong to one ranking.
    const auto q = sq::parse("harbor lights", now);
    CHECK(hs::title_admits("The harbor lights audit", q, false));
    CHECK(!hs::title_admits("reharbor lights", q, false));
    CHECK(hs::title_admits("reharbor lights", q, true));
    CHECK(index.tier("a", "harbor lights", q) == 0);
    CHECK(index.tier("a", "something else", q) == 1);
    CHECK(index.tier("b", "harbor lightsx", sq::parse("harbor lights ", now)) == 2);
    CHECK(index.tier("b", "nothing", q) == 3);
    // The phrase end boundary drops while typing.
    CHECK(hs::has_phrase("harbor lighthouse", sq::parse("harbor light", now)));
    CHECK(!hs::has_phrase("harbor lighthouse", sq::parse("harbor light ", now)));

    // The token budget spends prose first and counts the truncation.
    std::string noise;
    for (int i = 0; i < 21000; ++i) noise += "tok" + std::to_string(i) + " ";
    hs::MessageIndex big;
    big.put("x", {{hs::LineKind::Tool, noise, ""},
                  {hs::LineKind::Agent, "keptword survives", ""}});
    CHECK(big.doc("x")->truncated);
    CHECK(big.matches("x", sq::parse("keptword", now)));
    CHECK(big.truncated_docs() == 1);

    // Suggestions: names start unselected, values preselect, comma lists
    // complete their trailing segment, space: offers none.
    hs::SuggestionContext ctx;
    ctx.sections = {"Pinned", "Recents", "Archived"};
    const auto names = hs::suggestions("wi", ctx);
    CHECK(!names.values && names.rows.size() == 1 && names.rows[0].token == "within:");
    CHECK(names.rows[0].detail == "in the last 3, 7 or 30 days");
    const auto values = hs::suggestions("is:un", ctx);
    CHECK(values.values && values.rows.size() == 1);
    CHECK(values.rows[0].query == "is:unread ");
    const auto comma = hs::suggestions("is:unread,pi", ctx);
    CHECK(comma.rows.size() == 1 && comma.rows[0].query == "is:unread,pinned ");
    CHECK(hs::suggestions("space:", ctx).rows.empty());
    CHECK(hs::suggestions("i", ctx).rows.empty());
    const auto carried = hs::suggestions("during:last w", ctx);
    CHECK(carried.rows.size() == 1 && carried.rows[0].query == "during:last week ");
    const auto neg = hs::suggestions("-is:un", ctx);
    CHECK(neg.rows.size() == 1 && neg.rows[0].query == "-is:unread ");

    // A real-scale index stays a lookup, not a scan anyone can feel:
    // 500 sessions, every query shape the sidebar runs per keystroke.
    hs::MessageIndex scale;
    for (int i = 0; i < 500; ++i) {
        std::vector<hs::IndexLine> lines;
        for (int m = 0; m < 40; ++m)
            lines.push_back({m % 3 ? hs::LineKind::Agent : hs::LineKind::Tool,
                             "session " + std::to_string(i) + " message " +
                                 std::to_string(m) +
                                 " harbor ledger retry queue export shard " +
                                 std::to_string((i * 40 + m) % 977),
                             ""});
        scale.put("s" + std::to_string(i), std::move(lines));
    }
    int hits = 0;
    const auto wide = sq::parse("harbor led", now);
    for (int i = 0; i < 500; ++i)
        if (scale.matches("s" + std::to_string(i), wide)) ++hits;
    CHECK(hits == 500);
    CHECK(scale.content_docs() == 500);

    // Bytes bound the index, not the session count. A cached catalog at
    // the owner's scale retained 245,887,606 text bytes across 3,592 digests
    // and the token sets multiplied that into gigabytes resident, all
    // while the backend refused the list and Settings sat open. First
    // come keeps the room, because the feeder queues open and recent
    // conversations first; a refused upgrade keeps its preview, and
    // growth in content already held evicts what arrived last.
    {
        hs::MessageIndex bounded(14500);
        const auto body = [](const char* word, std::size_t repeats) {
            std::string text;
            for (std::size_t i = 0; i < repeats; ++i) text += std::string(word) + " ";
            return text;
        };
        CHECK(bounded.put("recent", {{hs::LineKind::Agent, body("alpha", 1000), ""}}));
        CHECK(bounded.put("older", {{hs::LineKind::Agent, body("bravo", 1000), ""}}));
        CHECK(bounded.put("late", {{hs::LineKind::Preview, "late preview", ""}}));
        CHECK(!bounded.put("late", {{hs::LineKind::Agent, body("charlie", 1000), ""}}));
        CHECK(bounded.at_ceiling());
        CHECK(bounded.accounted_bytes() <= 14500);
        CHECK(bounded.doc("recent") && bounded.doc("recent")->content);
        CHECK(bounded.doc("late") && !bounded.doc("late")->content);
        CHECK(bounded.matches("late", sq::parse("preview", now)));
        // Held content does not go stale at the ceiling.
        CHECK(bounded.put("recent", {{hs::LineKind::Agent, body("delta", 2000), ""}}));
        CHECK(bounded.accounted_bytes() <= 14500);
        CHECK(bounded.matches("recent", sq::parse("delta", now)));
        CHECK(bounded.doc("older") == nullptr);
    }

    // One enormous session cannot spend the whole budget either. Prose
    // survives a wall of tool output, and the newest tool line beats the
    // oldest when only some of them fit.
    {
        std::vector<hs::IndexLine> lines;
        for (int i = 0; i < 40; ++i) {
            std::string text;
            const std::string word = "toolword" + std::to_string(i) + " ";
            while (text.size() < 60000) text += word;
            lines.push_back({hs::LineKind::Tool, text, ""});
        }
        lines.push_back({hs::LineKind::Agent, "keptword survives the wall", ""});
        hs::MessageIndex huge;
        CHECK(huge.put("huge", std::move(lines)));
        CHECK(huge.doc("huge")->bytes <= hs::kMaxLineBytesPerSession);
        CHECK(huge.doc("huge")->truncated);
        CHECK(huge.matches("huge", sq::parse("keptword", now)));
        CHECK(huge.matches("huge", sq::parse("toolword39", now)));
        CHECK(!huge.matches("huge", sq::parse("toolword0", now)));
    }

    // Spilled lines: the postings match without the text, and ranking
    // and quoting bring the lines back through the provider. The same
    // word in many conversations is one dictionary entry, not one string
    // a conversation.
    {
        hs::MessageIndex spilled;
        int reads = 0;
        spilled.set_line_provider([&](const std::string& id) {
            ++reads;
            return std::vector<hs::IndexLine>{
                {hs::LineKind::Agent, "the harbor lights in " + id, "m1"},
                {hs::LineKind::Tool, "grep zanzibar", "m2"}};
        });
        for (int i = 0; i < 200; ++i) {
            const std::string id = "d" + std::to_string(i);
            CHECK(spilled.put_prepared(hs::MessageIndex::prepare(
                id,
                {{hs::LineKind::Agent, "the harbor lights in " + id, "m1"},
                 {hs::LineKind::Tool, "grep zanzibar", "m2"}},
                true)));
        }
        CHECK(spilled.doc("d7")->lines.empty());
        CHECK(spilled.doc("d7")->line_count == 2);
        CHECK(spilled.vocabulary() < 220);
        CHECK(spilled.matches("d7", sq::parse("harbor zanz", now)));
        CHECK(reads == 0);
        CHECK(spilled.tier("d7", "something", sq::parse("harbor lights", now)) == 1);
        const auto quote = spilled.snippet("d7", sq::parse("zanzibar", now));
        CHECK(quote && quote->kind == hs::LineKind::Tool);
        CHECK(reads == 1);  // ranking and quoting share the small cache
        // A one-word query ranks from the postings alone, and an
        // underscore is not a word start.
        const int before = reads;
        CHECK(spilled.tier("d8", "x", sq::parse("harb", now)) == 1);
        CHECK(reads == before);
        hs::MessageIndex glued;
        glued.put_prepared(hs::MessageIndex::prepare(
            "g", {{hs::LineKind::Tool, "foo_harbor bar_harborx", ""}}, true));
        CHECK(glued.tier("g", "x", sq::parse("harbor", now)) == 3);
        spilled.erase("d7");
        CHECK(!spilled.matches("d7", sq::parse("harbor", now)));
    }

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
