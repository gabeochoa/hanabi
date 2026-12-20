#pragma once

// Whether the backdrop should be moving right now, asked the same way by
// the frame policy and by the shell that renders it. The two disagreeing
// is the defect this file exists to prevent: a policy that wakes for an
// animation the shell won't advance burns frames on a still picture, and
// a shell that advances a field nobody wakes for is the half-second
// slideshow Gabe reported.

#include <chrono>

#include "ecs/ui_clock.h"
#include "native_extras.h"
#include "settings.h"
#include "ui/background.h"

namespace hanabi {

inline bool backdrop_moving() {
    const auto preset =
        background::preset_from_key(Settings::get().get_background());
    if (!background::animated(preset) || ui_clock::headless_run())
        return false;
    // AppKit's answers, a few times a second rather than a few times a
    // callback. A window that just hid keeps moving for a quarter of a
    // second, which nobody can see, by definition.
    struct Cached {
        std::chrono::steady_clock::time_point at{};
        bool visible = true, active = true, reduced = false;
    };
    static Cached cached;
    const auto now = std::chrono::steady_clock::now();
    if (now - cached.at > std::chrono::milliseconds(250)) {
        cached.at = now;
        cached.visible = os_window_visible();
        cached.active = os_app_active();
        cached.reduced = ui_clock::reduce_motion();
    }
    return background::backdrop_animating(preset, cached.reduced, cached.visible,
                                           cached.active, false);
}

}  // namespace hanabi
