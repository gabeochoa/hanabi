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

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
