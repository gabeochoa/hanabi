#pragma once

// Whether a tooltip is waiting out its dwell. The frame loop asks so it knows
// to keep drawing, and the tooltip system answers; that one bool used to sit
// in tooltip_system.h, which meant main.cpp compiled the whole system to read
// it and every tooltip edit rebuilt main.cpp with it.

namespace ecs {

inline bool& pending_reveal() {
    static bool value = false;
    return value;
}

}  // namespace ecs
