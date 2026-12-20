// The composer strip's chip labels follow the reference's rungs, while the
// rung itself comes from measuring the chips and actions that will draw.
// This covers the labels and the settle step's hard parts: hidden items
// cost nothing, stacking needs the squeezed row to overflow too, and the
// strip wraps rather than running off a 116 pane.
#include <cstdio>
#include <string>

#include "../../src/ecs/composer_strip.h"

static int failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);        \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

int main() {
    namespace S = ecs::model;
    const auto full = S::strip_fit_for_rung(0);
    const auto counts = S::strip_fit_for_rung(2);
    const auto bare = S::strip_fit_for_rung(3);
    const auto plain = S::strip_fit_for_rung(4);

    CHECK(full.counts_keep_unit && full.counts_keep_state_word && full.model_keeps_detail);
    CHECK(!counts.counts_keep_unit && counts.counts_keep_state_word && counts.model_keeps_detail);
    CHECK(!bare.counts_keep_unit && !bare.counts_keep_state_word && bare.model_keeps_detail);
    CHECK(!plain.model_keeps_detail);

    // Sub-agents: the running count with its state word while any child
    // runs, the total otherwise; singular on both branches.
    CHECK(S::sub_agents_chip_label(137, 0, full) == "137 sub-agents");
    CHECK(S::sub_agents_chip_label(1, 0, full) == "1 sub-agent");
    CHECK(S::sub_agents_chip_label(137, 0, counts) == "137");
    CHECK(S::sub_agents_chip_label(5, 1, full) == "1 sub-agent running");
    CHECK(S::sub_agents_chip_label(5, 2, full) == "2 sub-agents running");
    CHECK(S::sub_agents_chip_label(5, 1, counts) == "1 running");
    CHECK(S::sub_agents_chip_label(5, 1, bare) == "1");

    // Nodes and skills shed their unit at the same rung.
    CHECK(S::nodes_chip_label(2, full) == "2 nodes");
    CHECK(S::nodes_chip_label(1, full) == "1 node");
    CHECK(S::nodes_chip_label(0, full) == "0 nodes");
    CHECK(S::nodes_chip_label(2, counts) == "2");
    CHECK(S::skills_chip_label(8, full) == "8 skills");
    CHECK(S::skills_chip_label(1, full) == "1 skill");
    CHECK(S::skills_chip_label(21, counts) == "21");

    // Skills loaded: distinct by name, over the transcript's Skill events.
    api::Session s;
    for (const char* name : {"presto-query", "meta-cli", "presto-query"}) {
        api::Message m;
        m.kind = api::EventKind::Skill;
        m.text = name;
        s.messages.push_back(m);
    }
    api::Message plainText;
    plainText.text = "presto-query";
    s.messages.push_back(plainText);
    CHECK(S::distinct_skills_loaded(s) == 2);

    // The settle step. One chip that sheds evenly, attach + Send (54
    // with their gap), and the 6 between clusters: full wants 260.
    const S::StripItem chip{{200, 180, 160, 140, 120, 100, 80}};
    const std::vector<float> twoActions = {24, 24};
    CHECK(S::settle_strip(288, {chip}, twoActions, 0).rung == 0);
    CHECK(S::settle_strip(287, {chip}, twoActions, 0).rung == 1);
    // A hidden chip isn't in the vector, so it costs nothing: the same
    // pane that sheds words for one chip is full with none.
    CHECK(S::settle_strip(200, {}, twoActions, 0).rung == 0);
    // The action reserve counts drawn actions. Stop joining costs 30
    // and drops the rung that just fit.
    CHECK(S::settle_strip(288, {chip}, {24, 24, 24}, 0).rung == 2);
    // A caption needs its minimum on the line, or the ladder sheds.
    CHECK(S::settle_strip(288, {chip}, twoActions, S::kStripCaptionMin).rung == 3);

    // Stacking takes two facts. Squeezed at 140 exactly fits a 168 pane
    // on one line; one point narrower stacks, and the caption gets a row.
    const auto squeezed = S::settle_strip(168, {chip}, twoActions, 0);
    CHECK(squeezed.rung == 6 && !squeezed.stacked && squeezed.extra_h == 0);
    const auto stacked = S::settle_strip(167, {chip}, twoActions, S::kStripCaptionMin);
    CHECK(stacked.stacked && stacked.caption_row && stacked.chip_rows == 1);
    CHECK(stacked.action_rows == 1 && stacked.extra_h == 60);

    // At 116 the strip wraps and then the actions do. The slots are a
    // squeezed t2 in miniature: counts, model glyph, Tools glyph, meter.
    const std::vector<S::StripItem> narrow = {
        {{122, 122, 70, 34, 34, 34, 34}},
        {{63, 63, 34, 34, 34, 34, 34}},
        {{90, 90, 90, 90, 60, 40, 24}},
        {{95, 28, 28, 28, 28, 28, 28}},
        {{53, 53, 53, 53, 53, 53, 53}},
    };
    const auto tiny = S::settle_strip(116, narrow, {24, 24, 24}, S::kStripCaptionMin);
    CHECK(tiny.stacked && tiny.room == 88 && tiny.chip_rows == 3);
    CHECK(tiny.action_rows == 1 && tiny.extra_h == 120);
    CHECK(S::settle_strip(116, narrow, {24, 24, 24, 24}, 0).action_rows == 2);

    // Hysteresis only resists upgrading. Full wants 260: at 265 of room
    // the previous rung stands, at 280 it upgrades, and a previous rung
    // that no longer fits never survives.
    CHECK(S::settle_strip(293, {chip}, twoActions, 0, 1).rung == 1);
    CHECK(S::settle_strip(308, {chip}, twoActions, 0, 1).rung == 0);
    CHECK(S::settle_strip(287, {chip}, twoActions, 0, 0).rung == 1);

    if (failures == 0) std::printf("OK\n");
    return failures == 0 ? 0 : 1;
}
