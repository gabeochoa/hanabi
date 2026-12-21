// The composer strip's chip labels follow the reference's rungs, while the
// rung itself comes from measuring the chips and actions that will draw.
// This covers the labels and the settle step's hard parts: hidden items
// cost nothing, and the row fits one line at every width a pane can
// reach, 116 included, because chips leave before anything wraps.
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
    CHECK(S::nodes_chip_label(0, full) == "Nodes\xe2\x80\xa6");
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
    const S::StripItem chip{S::StripChip::Plan,
                            {200, 180, 160, 140, 120, 100, 80}};
    const std::vector<float> twoActions = {24, 24};
    CHECK(S::settle_strip(288, {chip}, twoActions).rung == 0);
    CHECK(S::settle_strip(287, {chip}, twoActions).rung == 1);
    // A hidden chip isn't in the vector, so it costs nothing: the same
    // pane that sheds words for one chip is full with none.
    CHECK(S::settle_strip(200, {}, twoActions).rung == 0);
    // The action reserve counts drawn actions. Stop joining costs 30
    // and drops the rung that just fit, which is all the first character
    // of a running thread can do now that nothing stacks.
    CHECK(S::settle_strip(288, {chip}, {24, 24, 24}).rung == 2);

    // Squeezed at 140 exactly fits a 168 pane. One point narrower the
    // chip leaves instead of the row growing a second line.
    const auto squeezed = S::settle_strip(168, {chip}, twoActions);
    CHECK(squeezed.rung == 6 && squeezed.draws(S::StripChip::Plan));
    const auto dropped = S::settle_strip(167, {chip}, twoActions);
    CHECK(dropped.rung == 6 && !dropped.draws(S::StripChip::Plan));
    CHECK(dropped.fits());

    // A squeezed conversation in miniature, in the reference's order,
    // with paperclip, cancel and Send on the right.
    const std::vector<S::StripItem> narrow = {
        {S::StripChip::Subagents, {122, 122, 70, 34, 34, 34, 34}},
        {S::StripChip::Nodes, {72, 72, 38, 38, 38, 38, 38}},
        {S::StripChip::Model, {120, 120, 120, 120, 80, 80, 24}},
        {S::StripChip::Layers, {28, 28, 28, 28, 28, 28, 28}},
        {S::StripChip::ContextBar, {53, 53, 53, 53, 53, 53, 53}},
        {S::StripChip::ContextLabel, {140, 105, 105, 0, 0, 0, 0}},
        {S::StripChip::Skills, {62, 62, 38, 38, 38, 38, 38}},
        {S::StripChip::Changes, {64, 64, 40, 40, 40, 40, 40}},
        {S::StripChip::Plan, {62, 62, 62, 62, 62, 62, 62}},
    };
    // Wide keeps the nouns, the token figure and the model; the stale
    // marker is what the first rung spends.
    const auto wide = S::settle_strip(800, narrow, {24, 24});
    CHECK(wide.rung <= 1 && wide.fits() && wide.gutter == 14);
    CHECK(wide.draws(S::StripChip::Plan) && wide.draws(S::StripChip::Layers));
    // At 116 the actions stay inside the pane and the chips are gone,
    // rather than three wrapped rows nobody can read.
    const auto tiny = S::settle_strip(116, narrow, {24, 24, 24});
    CHECK(tiny.rung == 6 && tiny.fits() && tiny.actions_w == 84);
    // Four actions alone outrun the 14 inset there, so the inset gives
    // before Send leaves the pane.
    const auto tiniest = S::settle_strip(116, narrow, {24, 24, 24, 24});
    CHECK(tiniest.fits() && tiniest.gutter < 14);
    // The promise at every width, not at the ones somebody remembered
    // to fixture: one row, nothing past the room.
    for (float pane = 116; pane <= 1400; pane += 1) {
        CHECK(S::settle_strip(pane, narrow, {24, 24, 24}).fits());
        CHECK(S::settle_strip(pane, narrow, {24, 24, 24, 24}).fits());
    }
    // Facts leave before controls. Somewhere in the sweep there's a
    // width that's lost the context bar and still holds the plan and
    // the layers control.
    bool sawThatWidth = false;
    for (float pane = 116; pane <= 500; pane += 1) {
        const auto plan = S::settle_strip(pane, narrow, {24, 24});
        if (!plan.draws(S::StripChip::ContextBar) &&
            plan.draws(S::StripChip::Plan) &&
            plan.draws(S::StripChip::Layers))
            sawThatWidth = true;
    }
    CHECK(sawThatWidth);

    // Hysteresis only resists upgrading. Full wants 260: at 265 of room
    // the previous rung stands, at 280 it upgrades, and a previous rung
    // that no longer fits never survives.
    CHECK(S::settle_strip(293, {chip}, twoActions, 1).rung == 1);
    CHECK(S::settle_strip(308, {chip}, twoActions, 1).rung == 0);
    CHECK(S::settle_strip(287, {chip}, twoActions, 0).rung == 1);

    // A short model name keeps what reads as a name.
    CHECK(S::short_model_name("Claude Opus 5") == "Opus 5");
    CHECK(S::short_model_name("GPT-5.5") == "GPT-5.5");
    CHECK(S::short_model_name("gemini-4-neon") == "gemini-4-neon");

    if (failures == 0) std::printf("OK\n");
    return failures == 0 ? 0 : 1;
}
