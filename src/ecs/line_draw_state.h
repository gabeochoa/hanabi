#pragma once

// What a transcript line's draw callbacks need, parked ON the line's entity.
//
// The callbacks used to capture it: the visible text, the find query and a
// shared_ptr holding the element's own id (which is not known until the
// element exists). That is a capture of two strings and a control block --
// well past libc++'s 24-byte std::function buffer, so the function itself was
// a malloc, the strings inside it were two more, and afterhours copies a
// ComponentConfig three times on the way into a widget, cloning all of it each
// time. Nine allocations per visible line per frame, for text the entity is
// already holding.
//
// An immediate-mode widget's ENTITY is the stable thing across frames -- that
// is the whole point of mk() -- so the state lives here and the callbacks
// capture one pointer to it, which fits the inline buffer and makes every
// clone free. Assigning into the existing strings reuses their capacity, so a
// steady frame allocates nothing at all.
//
// IT IS ITS OWN HEADER RATHER THAN A MEMBER OF components.h, and that is not
// tidiness. It needs ../ui/link_detect.h for the link runs, and components.h
// is included by the headless unit tests -- which then pull in
// find_highlight.h and text_select.h and fail to compile against a
// `draw_rectangle_rounded` the test build resolves to a different overload.
// The main binary built clean and three test binaries did not.

#include <cstddef>
#include <string>
#include <vector>

#include <afterhours/src/core/base_component.h>
#include <afterhours/src/core/entity.h>
#include "../ui/link_detect.h"

namespace ecs {

struct LineDrawState : public afterhours::BaseComponent {
    std::string text;
    std::string query;
    std::vector<std::size_t> findOffsets;
    // False when no transcript memo owns this line -- an artifact's report
    // -- so the band painter scans the line itself. An empty cached list
    // and no cache at all look identical otherwise, and the second one
    // would paint nothing.
    bool findCached = true;
    std::vector<hanabi::links::Link> links;
    afterhours::EntityID id = -1;
    // How the block's lines are laid out: the renderer's packed layout, or
    // one label per line with Line spacing's gap between (find_highlight.h).
    hanabi::find_highlight::Leading lead;
    // The runs and face the label drew, where it drew styled text: an
    // underline re-derived from plain text can't price bold or a globe.
    std::vector<afterhours::ui::TextSpan> spans;
    // The same runs with a face and size each, where the line host drew
    // them. Find, selection and links read this layout rather than
    // re-deriving a plainer one that breaks in different places.
    std::vector<hanabi::run_text::Run> runs;
    std::string face;
    float line_h = 0.0f;
    // The size at build time: a message side's scale is gone by the time
    // a draw callback runs, and the chrome's would re-wrap every line.
    float font_px = 0.0f;
};

}  // namespace ecs
