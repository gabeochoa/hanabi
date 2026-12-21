#include <cmath>
#include <cstdio>
#include <set>

#include "../../src/ui/status_glyph.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace sg = hanabi::status_glyph;
using G = ecs::model::StatusGlyph;
using S = sg::Shape;

int main() {
    // The defect this file exists for: Waiting drew Done's exact check
    // geometry in a different ink, and classification tests couldn't see
    // it. The shapes themselves are the assertion now.
    CHECK(sg::for_thread(G::Waiting) == S::Clock);
    CHECK(sg::for_thread(G::Done) == S::Check);
    CHECK(sg::for_thread(G::Asking) == S::Question);
    CHECK(sg::for_thread(G::Blocked) == S::Bang);
    CHECK(sg::for_thread(G::Blocked, true) == S::Cross);
    CHECK(sg::for_thread(G::Running) == S::Dial);
    CHECK(sg::for_thread(G::Idle) == S::Dot);
    CHECK(sg::for_thread(G::Paused) == S::Bars);
    CHECK(sg::for_thread(G::Frozen) == S::Snowflake);

    // No two thread states share a shape, failed included. Colour can
    // agree all it likes; the picture still says which state it is.
    std::set<S> shapes;
    for (const G g : {G::Running, G::Asking, G::Blocked, G::Waiting, G::Done,
                      G::Idle, G::Frozen, G::Paused})
        shapes.insert(sg::for_thread(g));
    shapes.insert(sg::for_thread(G::Blocked, true));
    CHECK(shapes.size() == 9);

    // A tool call's outcome. Cancelled used to look exactly like
    // completed, because the row only ever knew about failure.
    CHECK(sg::tool_outcome("running", false) == sg::Outcome::Running);
    CHECK(sg::tool_outcome("completed", false) == sg::Outcome::Completed);
    CHECK(sg::tool_outcome("success", false) == sg::Outcome::Completed);
    CHECK(sg::tool_outcome("failed", false) == sg::Outcome::Failed);
    CHECK(sg::tool_outcome("", true) == sg::Outcome::Failed);
    CHECK(sg::tool_outcome("cancelled", false) == sg::Outcome::Cancelled);
    CHECK(sg::tool_outcome("canceled", false) == sg::Outcome::Cancelled);
    // A cancelled call whose captured text also reads as an error is still
    // the call somebody stopped, not a call that broke.
    CHECK(sg::tool_outcome("cancelled", true) == sg::Outcome::Cancelled);
    CHECK(sg::tool_outcome("", false) == sg::Outcome::Unknown);
    CHECK(sg::for_outcome(sg::Outcome::Completed) !=
          sg::for_outcome(sg::Outcome::Cancelled));
    CHECK(sg::for_outcome(sg::Outcome::Cancelled) == S::SlashCircle);
    // The session gets the last word on a foreground spinner. The same
    // row stays live while its thread runs, and a background call can
    // honestly outlive the turn that started it.
    CHECK(sg::settled_tool_outcome("running", false, true, false) == sg::Outcome::Running);
    CHECK(sg::settled_tool_outcome("running", false, false, false) == sg::Outcome::Unknown);
    CHECK(sg::settled_tool_outcome("running", false, false, true) == sg::Outcome::Running);
    CHECK(sg::settled_tool_outcome("completed", false, false, false) == sg::Outcome::Completed);

    // Badges: the words win where they name a state, the tone decides the
    // rest, and an unnamed state gets the question mark.
    CHECK(sg::for_badge("Passed", "settled") == S::CheckCircle);
    CHECK(sg::for_badge("Landed", "settled") == S::DiscCheck);
    CHECK(sg::for_badge("Pending", "accent") == S::Clock);
    CHECK(sg::for_badge("Failed", "wrong") == S::XCircle);
    CHECK(sg::for_badge("Blocked", "wrong") == S::Bang);
    CHECK(sg::for_badge("In Progress", "active") == S::Dial);
    CHECK(sg::for_badge("Abandoned", "wrong") == S::SlashCircle);
    CHECK(sg::for_badge("High", "wrong") == S::Bang);
    CHECK(sg::for_badge("Low", "quiet") == S::Ring);
    CHECK(sg::for_badge("Beta", "info") == S::InfoCircle);
    CHECK(sg::for_badge("Beta", "neutral") == S::Ring);
    CHECK(sg::for_badge("Zebra", "") == S::Question);

    // A spinner turns between frames. At the periodic cadence the loop
    // buys, consecutive frames are 36 degrees apart -- not the same
    // picture, and not the four-radian jump a whole-seconds clock made.
    CHECK(std::fabs(sg::spinner_angle(0.0) + 90.0f) < 0.01f);
    CHECK(std::fabs(sg::spinner_angle(0.1) - sg::spinner_angle(0.0) - 36.0f) < 0.01f);
    CHECK(std::fabs(sg::spinner_angle(1.25) - sg::spinner_angle(0.25)) < 0.01f);
    CHECK(sg::spinner_angle(0.4, true) == sg::spinner_angle(0.0));

    // Four verbs, four pictures. They all drew an X.
    std::set<sg::Icon> icons;
    for (const char* name : {"delete", "edit", "undo", "reopen", "calendar",
                             "person", "warning", "error"}) {
        const auto icon = sg::drawn_icon(name);
        CHECK(icon.has_value());
        if (icon) icons.insert(*icon);
    }
    CHECK(icons.size() == 8);
    CHECK(!sg::drawn_icon("search"));  // the atlas carries it honestly

    // The live marks share one geometry: nine dots on a 4pt pitch, three
    // on a 6pt pitch, every dot at its resting share in a capture or
    // under Reduce Motion.
    CHECK(sg::kDotGrid[0].x == -4.0f && sg::kDotGrid[8].x == 4.0f);
    CHECK(sg::kDotGrid[4].x == 0.0f && sg::kDotGrid[4].y == 0.0f);
    CHECK(sg::kEllipsis[0].x == -6.0f && sg::kEllipsis[2].x == 6.0f);
    for (const auto c : sg::kDotGrid) {
        CHECK(sg::dot_pulse(c, 0.0) == 0.5f);
        CHECK(sg::dot_pulse(c, 1.7, true) == 0.5f);
    }
    CHECK(sg::dot_pulse(sg::kDotGrid[0], 1.0) != sg::dot_pulse(sg::kDotGrid[8], 1.0));
    // Faces moves success and nothing else. The pane header used to be the
    // one thing that changed, which is exactly backwards.
    CHECK(sg::faces_outcome(sg::Outcome::Completed));
    CHECK(!sg::faces_outcome(sg::Outcome::Failed));
    CHECK(!sg::faces_outcome(sg::Outcome::Running));
    CHECK(!sg::faces_outcome(sg::Outcome::Cancelled));

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
