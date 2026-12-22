// Children under their parent: who folds, what the glyph slot is for, and
// that expansion follows the THREAD rather than the row it happened to be on.
#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ecs/child_rows.h"
#include "../../src/ecs/thread_model.h"

static int failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);       \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

static api::SessionSummary child(const char* id, const char* parent) {
    api::SessionSummary s;
    s.id = id;
    s.parent_id = parent;
    return s;
}

int main() {
    namespace M = ecs::model;

    // The glyph slot: status alone without children; with them it folds, and
    // it keeps its mark when the thread wants something.
    CHECK(M::row_glyph_role(false, false) == M::RowGlyphRole::Status);
    CHECK(M::row_glyph_role(false, true) == M::RowGlyphRole::Status);
    CHECK(M::row_glyph_role(true, false) == M::RowGlyphRole::Fold);
    CHECK(M::row_glyph_role(true, true) == M::RowGlyphRole::MarkedFold);

    std::vector<api::SessionSummary> kids = {
        child("c1", "p1"), child("c2", "p1"), child("c3", "p2"),
        child("orphan", "")};
    M::ChildIndex index;
    index.sync(kids, 1);
    CHECK(index.count_for("p1") == 2);
    CHECK(index.count_for("p2") == 1);
    CHECK(index.count_for("p3") == 0);
    CHECK(index.find("p3") == nullptr);
    CHECK(index.find("p1") != nullptr && index.find("p1")->front()->id == "c1");
    // A child with no parent belongs to nobody rather than to everybody.
    CHECK(index.count_for("") == 0);

    // The same revision does not rebuild; a new one does.
    const std::size_t built = index.rebuilds();
    index.sync(kids, 1);
    CHECK(index.rebuilds() == built);
    index.sync(kids, 2);
    CHECK(index.rebuilds() == built + 1);

    // Expansion is by id, so a list that reorders cannot fold the wrong row.
    std::vector<std::string> expanded;
    CHECK(!M::children_shown(expanded, "p1"));
    M::toggle_children(expanded, "p1");
    CHECK(M::children_shown(expanded, "p1"));
    CHECK(!M::children_shown(expanded, "p2"));
    M::toggle_children(expanded, "p2");
    M::toggle_children(expanded, "p1");
    CHECK(!M::children_shown(expanded, "p1"));
    CHECK(M::children_shown(expanded, "p2"));

    // The list as drawn: parents in order, an unfolded parent's children
    // beneath it, a child that is also a member drawn once, and the drop
    // index counting parents only.
    api::SessionSummary p1; p1.id = "p1";
    api::SessionSummary p2; p2.id = "p2";
    api::SessionSummary c1m; c1m.id = "c1";  // c1 is ALSO a member row
    std::vector<const api::SessionSummary*> members = {&p1, &c1m, &p2};
    std::vector<std::string> open = {"p1", "p2"};
    std::vector<M::VisibleRow> vis;
    M::flatten_visible(members, 3, index, open, vis);
    // p1, (c1 skipped: it is a member), c2, c1(member), p2, c3
    CHECK(vis.size() == 5);
    CHECK(vis[0].s->id == "p1" && !vis[0].child);
    CHECK(vis[1].s->id == "c2" && vis[1].child && vis[1].parentIndex == 0);
    CHECK(vis[2].s->id == "c1" && !vis[2].child);
    CHECK(vis[3].s->id == "p2" && !vis[3].child && vis[3].parentIndex == 2);
    CHECK(vis[4].s->id == "c3" && vis[4].child);
    // Drop gaps: before p1 = 0; between p1 and its child c2 = 1; between c2
    // and c1 = 1 (a child adds nothing); after everything = 3 parents.
    CHECK(M::parent_drop_index(vis, 0) == 0);
    CHECK(M::parent_drop_index(vis, 1) == 1);
    CHECK(M::parent_drop_index(vis, 2) == 1);
    CHECK(M::parent_drop_index(vis, 5) == 3);
    CHECK(M::parent_drop_index(vis, 99) == 3);
    // A limit shorter than the members cuts parents AND their children.
    M::flatten_visible(members, 1, index, open, vis);
    CHECK(vis.size() == 3);  // p1, c1 (not a member within the limit), c2

    // The row marks: one decision prices the title and draws the marks, so
    // hiding one has to give its width back. The thread under test earns
    // every mark at once -- starred outside the pinned section, muted,
    // archived without children, and three children with one working.
    {
        api::SessionSummary s;
        s.id = "marked";
        s.starred = true;
        s.muted = true;
        s.sub_agent_count = 3;
        s.sub_agent_running_count = 1;
        const M::RowMarkChoices all;
        const M::RowMarks on = M::row_marks(s, all, true, false, false);
        CHECK(on.status && on.pin && on.muted_bell && on.archive && on.last_updated);
        CHECK(on.subagent_label == "1/3" && on.subagent_live);
        // Age 30 + count 52 + colour 20 + unread 22 + pin/bell/archive 60.
        CHECK(M::row_marks_trailing_width(on, 30.0f, true, true) == 184.0f);

        // The facts still rule where they always did: no pin inside the
        // pinned section, and an archived parent folds instead of gaining
        // an archive mark.
        CHECK(!M::row_marks(s, all, true, true, false).pin);
        CHECK(!M::row_marks(s, all, true, false, true).archive);
        CHECK(!M::row_marks(s, all, false, false, false).archive);

        // Each choice hides only its own mark, and the width follows.
        M::RowMarkChoices c = all;
        c.status = false;
        CHECK(!M::row_marks(s, c, true, false, false).status);
        c = all; c.pin = false;
        M::RowMarks m = M::row_marks(s, c, true, false, false);
        CHECK(!m.pin && m.muted_bell && m.archive);
        CHECK(M::row_marks_trailing_width(m, 30.0f, true, true) == 164.0f);
        c = all; c.muted_bell = false;
        m = M::row_marks(s, c, true, false, false);
        CHECK(!m.muted_bell && M::row_marks_trailing_width(m, 30.0f, true, true) == 164.0f);
        c = all; c.archive = false;
        m = M::row_marks(s, c, true, false, false);
        CHECK(!m.archive && M::row_marks_trailing_width(m, 30.0f, true, true) == 164.0f);
        c = all; c.last_updated = false;
        m = M::row_marks(s, c, true, false, false);
        // The measured age is passed in anyway; hiding it still frees it.
        CHECK(!m.last_updated && M::row_marks_trailing_width(m, 30.0f, true, true) == 154.0f);

        // The count's two halves. Both on is the label the row always drew;
        // the total alone never borrows the working number or its colour,
        // and the working count alone leaves no column of zeroes behind.
        CHECK(M::sub_agent_label(s) == "1/3");
        c = all; c.working_subagents = false;
        m = M::row_marks(s, c, true, false, false);
        CHECK(m.subagent_label == "3" && !m.subagent_live);
        CHECK(M::row_marks_count_width(m) == M::kRowSubagentCountW);
        c = all; c.subagent_total = false;
        m = M::row_marks(s, c, true, false, false);
        CHECK(m.subagent_label == "1" && m.subagent_live);
        c.subagent_total = false; c.working_subagents = false;
        m = M::row_marks(s, c, true, false, false);
        CHECK(m.subagent_label.empty() && !m.subagent_live);
        CHECK(M::row_marks_count_width(m) == 0.0f);
        CHECK(M::row_marks_trailing_width(m, 30.0f, true, true) == 132.0f);

        api::SessionSummary settled = s;
        settled.sub_agent_running_count = 0;
        CHECK(M::sub_agent_label(settled, true, true) == "3");
        CHECK(!M::row_marks(settled, all, true, false, false).subagent_live);
        CHECK(M::sub_agent_label(settled, true, false) == "3");
        CHECK(M::sub_agent_label(settled, false, true).empty());
        api::SessionSummary busy = s;
        busy.sub_agent_running_count = 3;
        CHECK(M::sub_agent_label(busy, true, true) == "3");  // never "3/3"
        CHECK(M::row_marks(busy, all, true, false, false).subagent_live);
        CHECK(M::sub_agent_label(busy, false, true) == "3");
        api::SessionSummary none = s;
        none.sub_agent_count = 0;
        none.sub_agent_running_count = 0;
        CHECK(M::sub_agent_label(none, true, true).empty());
        // A wire count that disagrees with itself can't print a fraction
        // larger than its total.
        busy.sub_agent_running_count = 9;
        CHECK(M::sub_agent_label(busy, true, true) == "3");
        CHECK(M::sub_agent_label(busy, false, true) == "3");
    }

    {
        // A fold over both halves: the count comes from the file while
        // the fold is shut, and opening it puts the archived children
        // back where the catalog had them rather than behind the live
        // ones.
        api::ColdCatalog cold;
        auto a1 = child("a1", "p1"); a1.catalog_order = 0;
        auto a3 = child("a3", "p1"); a3.catalog_order = 2;
        cold.replace_rows({a1, a3});
        std::vector<api::SessionSummary> hot{child("live", "p1")};
        hot[0].catalog_order = 1;
        M::ChildIndex folded;
        std::vector<std::string> none;
        folded.sync(hot, 1, &cold, &none, 1);
        CHECK(folded.count_for("p1") == 3);
        CHECK(folded.find("p1")->size() == 1);  // nothing hydrated yet
        std::vector<std::string> open{"p1"};
        folded.sync(hot, 1, &cold, &open, 2);
        const auto* kids = folded.find("p1");
        CHECK(kids != nullptr && kids->size() == 3);
        if (kids != nullptr && kids->size() == 3)
            CHECK((*kids)[0]->id == "a1" && (*kids)[1]->id == "live" &&
                  (*kids)[2]->id == "a3");
        CHECK(folded.count_for("p1") == 3);
    }

    if (failures == 0) std::printf("OK\n");
    return failures == 0 ? 0 : 1;
}
