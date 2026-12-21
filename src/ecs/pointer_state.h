#pragma once

// What the pointer last touched, and which frame that was.
//
// The frame loop asks for the frame count so it can tell an element
// spinner that drew last frame from one that scrolled away, and the
// pointer system answers. This state used to sit in
// pointer_state_system.h, which would have meant main.cpp compiling
// the whole system to read one counter, undoing the split that took
// the systems out of it. Same seam as tooltip_state.h.

#include <string>

#include <afterhours/src/core/entity.h>

namespace ecs {

struct PointerState {
    afterhours::EntityID hot = -1;
    std::string hot_name;
    bool ever_moved = false;
    bool edge_last_frame = false;
    afterhours::EntityID edge_hot = -1;
    unsigned long frame = 0;
};

inline PointerState& pointer_state() {
    static PointerState value;
    return value;
}

}  // namespace ecs
