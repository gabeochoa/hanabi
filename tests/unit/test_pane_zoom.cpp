// Semantic pane zoom: which stops a pinch can take, when a gesture steps,
// and what the shell draws when it roots at one.
//
// The shell half matters as much as the path half. Zooming is a render root
// rather than a second layout, so these checks hold the pane indices still
// while the root moves -- a zoomed cell that came back as pane 0 would draw
// another thread's transcript in the right rectangle, which no geometry
// assertion about rectangles alone would catch.

#include <cmath>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "../../src/core/layout_json.h"
#include "../../src/ecs/shell_layout.h"

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                \
        }                                                              \
    } while (0)

namespace M = ecs::model;

static std::string joined(std::span<const std::string> parts) {
    std::string out;
    for (const std::string& part : parts)
        out += (out.empty() ? "" : ",") + part;
    return out;
}

// row(tabs(t1,t2), tabs(group(row(tabs(t4,t5),tabs(t6))), t3)), with the
// Multiplex selected: the imported shape the scripted tests share.
static M::LayoutDocument fixture() {
    M::LayoutDocument doc = M::empty_layout_document();
    for (const char* id : {"t1", "t2", "t3", "t4", "t5", "t6"})
        doc.items[id] = M::layout_item_for(id);
    M::LayoutNode cellA = M::layout_tabs(
        "tb2", {M::layout_panel("p4", "t4"), M::layout_panel("p5", "t5")});
    M::LayoutNode cellB = M::layout_tabs("tb3", {M::layout_panel("p6", "t6")});
    M::LayoutNode group = M::layout_group(
        "g1", "Multiplex view",
        M::layout_split("sp2", M::LayoutAxis::Row, {cellA, cellB}, {0.5, 0.5}));
    M::LayoutNode right =
        M::layout_tabs("tb4", {group, M::layout_panel("p3", "t3")});
    M::LayoutNode left = M::layout_tabs(
        "tb1", {M::layout_panel("p1", "t1"), M::layout_panel("p2", "t2")});
    M::LayoutWindow window;
    window.id = "w1";
    window.root =
        M::layout_split("sp1", M::LayoutAxis::Row, {left, right}, {0.42, 0.58});
    window.info.focused = "p1";
    doc.windows = {window};
    doc.activeWindow = "w1";
    M::normalize_document(doc);
    return doc;
}

static void test_stops_are_semantic() {
    M::LayoutDocument doc = fixture();
    const M::LayoutWindow& window = *doc.live_window();
    // Splits and strips aren't stops, and a cell's path names its Multiplex.
    CHECK(joined(M::pane_zoom_semantic_path(window, "p4")) == "g1,p4");
    CHECK(joined(M::pane_zoom_semantic_path(window, "g1")) == "g1");
    CHECK(joined(M::pane_zoom_semantic_path(window, "tb2")) == "g1");
    CHECK(joined(M::pane_zoom_semantic_path(window, "sp1")).empty());
    CHECK(joined(M::pane_zoom_semantic_path(window, "p1")) == "p1");

    // One level a pinch: a cell the reader hasn't entered takes the
    // Multiplex first, and the next pinch takes the cell.
    M::PaneZoomPath path{"w1", {}};
    path = M::pane_zoom_in(path, "p4", doc);
    CHECK(joined(path.nodes) == "g1");
    path = M::pane_zoom_in(path, "p4", doc);
    CHECK(joined(path.nodes) == "g1,p4");
    // A plain leaf is the end.
    CHECK(M::pane_zoom_in(path, "p4", doc) == path);
    CHECK(joined(M::pane_zoom_out(path, doc).nodes) == "g1");
    CHECK(M::pane_zoom_out(M::PaneZoomPath{"w1", {}}, doc).nodes.empty());

    // A split pane is one step from the top, because nothing semantic
    // stands between the window and its panel.
    CHECK(joined(M::pane_zoom_in({"w1", {}}, "p1", doc).nodes) == "p1");

    // Switching tabs while zoomed to a leaf, onto a Multiplex in the same
    // strip, is never a dead end: the next pinch dives into the group and
    // takes its own path, so no panel ends up with levels under it.
    CHECK(M::layout_select(doc, "hanabi:group/g1"));
    const M::PaneZoomPath leaf{"w1", {"p3"}};
    CHECK(M::pane_zoom_next_stop(leaf.nodes, "p4", *doc.live_window()) == "g1");
    CHECK(joined(M::pane_zoom_in(leaf, "p4", doc).nodes) == "g1");
}

static void test_trim_lands_on_the_nearest_level_that_exists() {
    M::LayoutDocument doc = fixture();
    // Closing the zoomed panel leaves its Multiplex.
    CHECK(M::layout_close(doc, "t4"));
    CHECK(joined(M::pane_zoom_trim({"w1", {"g1", "p4"}}, doc).nodes) == "g1");
    // Deleting the Multiplex leaves the window.
    M::LayoutDocument gone = fixture();
    CHECK(M::layout_close(gone, "hanabi:group/g1"));
    CHECK(M::pane_zoom_trim({"w1", {"g1", "p4"}}, gone).nodes.empty());
    // A path that was never a chain, a structural node, and a panel with
    // levels under it all stop where they stop making sense.
    const M::LayoutDocument whole = fixture();
    CHECK(M::pane_zoom_trim({"w1", {"p1", "g1"}}, whole).nodes ==
          std::vector<std::string>{"p1"});
    CHECK(M::pane_zoom_trim({"w1", {"sp1"}}, whole).nodes.empty());
    CHECK(M::pane_zoom_trim({"w1", {"tb2", "p4"}}, whole).nodes.empty());
    CHECK(M::pane_zoom_trim({"w1", {"nope"}}, whole).nodes.empty());
    // Another window's path doesn't name this window's nodes by accident:
    // it trims to the live window only when the nodes really are here.
    CHECK(M::pane_zoom_trim({"other", {"g1"}}, whole).window == "w1");
}

static void test_a_trailing_panel_draws_as_its_strip() {
    const M::LayoutDocument doc = fixture();
    const M::LayoutNode* root = M::pane_zoom_root({"w1", {"g1", "p4"}}, doc);
    CHECK(root != nullptr && root->id == "tb2");
    CHECK(M::pane_zoom_root({"w1", {"g1"}}, doc)->id == "g1");
    CHECK(M::pane_zoom_root({"w1", {}}, doc) == nullptr);
    // The sibling the reader switches to stands at the root too.
    CHECK(M::pane_zoom_is_root_panel({"w1", {"g1", "p4"}}, "p5", doc));
    CHECK(!M::pane_zoom_is_root_panel({"w1", {"g1", "p4"}}, "p6", doc));
    CHECK(M::pane_zoom_deepest(doc.live_window()->root) == 1);
}

static void test_the_frame_roots_without_renumbering_panes() {
    const M::LayoutDocument doc = fixture();
    const M::LayoutWindow& window = *doc.live_window();
    const M::LayoutRect ws{216, 20, 876, 732};
    const M::ShellFrame whole = M::shell_frame(doc, window, ws, 37);
    CHECK(whole.leaves.size() == 4);  // two top strips, two cells
    CHECK(joined(M::shell_pane_order(doc, window)) == "tb1,tb4,tb2,tb3");

    // Inside the Multiplex: its stage fills the workspace, the mini stands
    // 4 in, and the cells are still panes 2 and 3.
    const M::ShellFrame group =
        M::shell_frame(doc, window, ws, 37, 36, {"w1", {"g1"}});
    CHECK(group.zoom_root == "g1");
    CHECK(group.stages.size() == 1 && group.stages[0].stage == ws);
    CHECK(group.stages[0].mini.x == ws.x + 4 &&
          group.stages[0].mini.y == ws.y + 4);
    CHECK(group.leaves.size() == 2);
    CHECK(group.leaves[0].tabs == "tb2" && group.leaves[0].pane == 2);
    CHECK(group.leaves[1].tabs == "tb3" && group.leaves[1].pane == 3);
    CHECK(group.leaves[0].mini && group.leaves[1].mini);

    // All the way into a cell: one mini strip over the whole workspace, with
    // its siblings and its + still in it, because the root is the strip.
    const M::ShellFrame cell =
        M::shell_frame(doc, window, ws, 37, 36, {"w1", {"g1", "p4"}});
    CHECK(cell.leaves.size() == 1 && cell.leaves[0].rect == ws);
    CHECK(cell.leaves[0].pane == 2 && cell.leaves[0].mini);
    CHECK(cell.stages.empty() && cell.dividers.empty());

    // A split pane keeps its outer chrome and its pane index.
    const M::ShellFrame split =
        M::shell_frame(doc, window, ws, 37, 36, {"w1", {"p1"}});
    CHECK(split.leaves.size() == 1 && !split.leaves[0].mini);
    CHECK(split.leaves[0].pane == 0 && split.leaves[0].first_top);

    // The right split pane is the first drawn outer strip while zoomed, so
    // it's the one that pays the traffic lights' room.
    const M::ShellFrame right =
        M::shell_frame(doc, window, ws, 37, 36, {"w1", {"p3"}});
    CHECK(right.leaves[0].pane == 1 && right.leaves[0].first_top);

    // Resizing is the same walk over a different workspace: the root, the
    // pane and the mini inset all survive it.
    const M::ShellFrame small = M::shell_frame(doc, window, {216, 20, 500, 400},
                                               37, 36, {"w1", {"g1", "p4"}});
    CHECK(small.leaves.size() == 1 && small.leaves[0].rect.width == 500);
    CHECK(small.leaves[0].pane == 2);
}

static void test_a_zoom_only_strip_still_gets_a_pane() {
    // Something outside the zoom moves an ancestor's selection, so the whole
    // window no longer shows the Multiplex. Its cells are still on screen.
    M::LayoutDocument doc = fixture();
    CHECK(M::layout_select(doc, "t3"));
    const M::LayoutWindow& window = *doc.live_window();
    CHECK(joined(M::shell_pane_order(doc, window)) == "tb1,tb4");
    CHECK(joined(M::shell_pane_order(doc, window, {"w1", {"g1", "p4"}})) ==
          "tb1,tb4,tb2");
    const M::ShellFrame frame = M::shell_frame(doc, window, {216, 20, 876, 732},
                                               37, 36, {"w1", {"g1"}});
    CHECK(frame.leaves.size() == 2 && frame.leaves[0].pane == 2);
}

static void test_hit_testing_and_tiles() {
    const M::LayoutDocument doc = fixture();
    const M::LayoutWindow& window = *doc.live_window();
    const M::ShellFrame frame =
        M::shell_frame(doc, window, {216, 20, 876, 732}, 37);
    // The smallest card under the fingers wins, so a cell is reachable
    // inside the pane holding it.
    const M::ShellLeaf& cell = frame.leaves[2];
    CHECK(M::shell_hit_node(frame, window, cell.rect.x + 10,
                            cell.rect.y + 10) == "p4");
    CHECK(M::shell_hit_node(frame, window, 230, 300) == "p1");
    CHECK(M::shell_hit_node(frame, window, 10, 10).empty());
    // A Multiplex's tile is its stage; a panel's is its whole card.
    CHECK(M::shell_tile_rect(frame, window, "g1") == frame.stages[0].stage);
    CHECK(M::shell_tile_rect(frame, window, "p4") == cell.rect);
    CHECK(!M::shell_tile_rect(frame, window, "nope"));
}

static void test_one_level_a_pinch() {
    using M::PinchPhase;
    M::PinchTracker tracker;
    // Movements accumulate, and the highlight reads the same number.
    CHECK(!tracker.feed(0.1, PinchPhase::Began, 0.0));
    CHECK(std::abs(tracker.progress() - 0.1 / 0.22) < 1e-9);
    CHECK(!tracker.feed(0.1, PinchPhase::Changed, 0.02));
    CHECK(tracker.feed(0.05, PinchPhase::Changed, 0.04) == M::PinchStep::In);
    // The rest of the same fingers can't step again, whatever phases the
    // re-root provokes. This is the hardware defect the latch exists for.
    CHECK(!tracker.feed(0.5, PinchPhase::Changed, 0.06));
    CHECK(!tracker.feed(0.0, PinchPhase::Ended, 0.08));
    CHECK(!tracker.feed(0.5, PinchPhase::Began, 0.10));
    CHECK(!tracker.armed(0.10));
    // An idle gap ends the gesture, but the cooldown still holds.
    CHECK(!tracker.feed(0.5, PinchPhase::Began, 0.40));
    CHECK(tracker.feed(-0.3, PinchPhase::Changed, 0.80) == M::PinchStep::Out);

    // A cancelled gesture that never stepped leaves nothing behind.
    M::PinchTracker quiet;
    CHECK(!quiet.feed(0.2, PinchPhase::Began, 0.0));
    CHECK(!quiet.feed(0.0, PinchPhase::Cancelled, 0.02));
    CHECK(quiet.progress() == 0.0);
    CHECK(!quiet.feed(0.2, PinchPhase::Began, 0.04));
}

// What a trackpad actually sends: a tick every twelve milliseconds or so,
// each one about a hundredth, not the 0.3 a script used to state in one
// event. Nineteen ticks of 0.012 is 0.228 against a 0.22 threshold, so
// this steps only if every tick counted -- the began included, and the
// still moment in the middle included. Dropping any one of them, or
// resetting the sum at a phase, leaves the reader pinching at nothing.
static void test_a_real_pinch_is_many_small_ticks() {
    using M::PinchPhase;
    M::PinchTracker tracker;
    double time = 0.0;
    for (int tick = 0; tick < 18; ++tick, time += 0.012) {
        CHECK(!tracker.feed(0.012,
                            tick == 0 ? PinchPhase::Began : PinchPhase::Changed,
                            time));
        if (tick == 8) {
            // Fingers holding still mid-gesture. AppKit calls it stationary
            // and the bridge reads that as changed carrying nothing.
            time += 0.012;
            CHECK(!tracker.feed(0.0, PinchPhase::Changed, time));
        }
    }
    CHECK(std::abs(tracker.progress() - 18 * 0.012 / 0.22) < 1e-9);
    CHECK(tracker.feed(0.012, PinchPhase::Changed, time) == M::PinchStep::In);
    // The hand carries on past the threshold, and none of it steps again.
    for (int tick = 0; tick < 10; ++tick) {
        time += 0.012;
        CHECK(!tracker.feed(0.012, PinchPhase::Changed, time));
    }
    CHECK(!tracker.feed(0.0, PinchPhase::Ended, time + 0.012));

    // Pinching back is the same shape with the sign turned over, once the
    // cooldown has passed.
    time += 1.0;
    for (int tick = 0; tick < 18; ++tick, time += 0.012)
        CHECK(!tracker.feed(-0.012,
                            tick == 0 ? PinchPhase::Began : PinchPhase::Changed,
                            time));
    CHECK(tracker.feed(-0.012, PinchPhase::Changed, time) ==
          M::PinchStep::Out);

    // The idle gap is the other half of it, and it's measured between ticks
    // rather than across the gesture: a hand that stops for longer than the
    // gap starts again from nothing, however far it had got.
    M::PinchTracker hesitant;
    time = 0.0;
    for (int tick = 0; tick < 18; ++tick, time += 0.012)
        CHECK(!hesitant.feed(0.012,
                             tick == 0 ? PinchPhase::Began : PinchPhase::Changed,
                             time));
    CHECK(!hesitant.feed(0.012, PinchPhase::Changed, time + 0.2));
    CHECK(std::abs(hesitant.progress() - 0.012 / 0.22) < 1e-9);
}

static void test_the_portal_and_the_stored_path() {
    const M::LayoutRect tile{600, 57, 400, 600};
    const M::LayoutRect ws{216, 20, 876, 732};
    CHECK(M::pane_zoom_portal_rect(tile, ws, 0.0) == tile);
    CHECK(M::pane_zoom_portal_rect(tile, ws, 1.0) == ws);
    CHECK(M::pane_zoom_portal_rect(tile, ws, -1.0) == tile);
    CHECK(M::pane_zoom_portal_rect(tile, ws, 2.0) == ws);
    const M::LayoutRect half = M::pane_zoom_portal_rect(tile, ws, 0.5);
    CHECK(half.x == 408 && half.width == 638);

    const M::PaneZoomPath path{"w1", {"g1", "p4"}};
    CHECK(M::pane_zoom_decode(M::pane_zoom_encode(path)) == path);
    CHECK(M::pane_zoom_encode({"w1", {}}).empty());
    CHECK(M::pane_zoom_decode("").nodes.empty());
    CHECK(M::pane_zoom_decode("w1").nodes.empty());

    // Escape belongs to whatever is up, and only an unclaimed press zooms.
    CHECK(M::pane_zoom_escape_owner(true, true, false, false, false) ==
          M::PaneZoomEscape::Composer);
    CHECK(M::pane_zoom_escape_owner(true, false, true, false, false) ==
          M::PaneZoomEscape::Find);
    CHECK(M::pane_zoom_escape_owner(true, false, false, true, false) ==
          M::PaneZoomEscape::Menu);
    CHECK(M::pane_zoom_escape_owner(true, false, false, false, true) ==
          M::PaneZoomEscape::Sheet);
    CHECK(M::pane_zoom_escape_owner(true, false, false, false, false) ==
          M::PaneZoomEscape::Zoom);
    CHECK(M::pane_zoom_escape_owner(false, false, false, false, false) ==
          M::PaneZoomEscape::None);
}

int main() {
    test_stops_are_semantic();
    test_trim_lands_on_the_nearest_level_that_exists();
    test_a_trailing_panel_draws_as_its_strip();
    test_the_frame_roots_without_renumbering_panes();
    test_a_zoom_only_strip_still_gets_a_pane();
    test_hit_testing_and_tiles();
    test_one_level_a_pinch();
    test_a_real_pinch_is_many_small_ticks();
    test_the_portal_and_the_stored_path();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("all passed\n");
    return 0;
}
