#pragma once

// Whether the backdrop should be moving right now, asked the same way by
// the frame policy and by the shell that renders it. The two disagreeing
// is the defect this file exists to prevent: a policy that wakes for an
// animation the shell won't advance burns frames on a still picture, and
// a shell that advances a field nobody wakes for is the half-second
// slideshow the owner reported.

#include <chrono>

#include "ecs/ui_clock.h"
#include "native_extras.h"
#include "settings.h"
#include "ui/background.h"

namespace hanabi {

// How long the reader has to have touched nothing, anywhere on the
// machine, before the backdrop stops. The cadence in frame_activity.h
// already cuts a frontmost idle window to about a quarter of the core
// it measured, but a quarter of a core forever is still a laptop fan
// for a picture nobody is looking at, and this is the half that costs
// nothing to give up: the transcript warmer's 30 seconds is a pause in
// typing, where ninety without a key, a scroll or a pointer move in any
// app is reading something long or being away from the desk. The field
// freezes where it stands rather than fading or stepping, and the next
// input resumes it within the cache below plus one idle pulse. What it
// resumes to is the shared wall clock, so the scene does jump to where
// the clock got to -- for the smoke that's lights somewhere else, the
// way waking the display into an animated wallpaper already looks.
inline constexpr double kBackdropReaderIdleSeconds = 90.0;

inline bool backdrop_moving() {
    const auto preset =
        background::preset_from_key(Settings::get().get_background());
    if (!background::animated(preset) || ui_clock::headless_run())
        return false;
    // AppKit's answers, a few times a second rather than a few times a
    // callback. A window that just hid keeps moving for a quarter of a
    // second, which nobody can see, by definition.
    struct Cached {
        std::chrono::steady_clock::time_point started =
            std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point at{};
        bool visible = true, active = true, reduced = false;
        bool reader_idle = false;
    };
    static Cached cached;
    const auto now = std::chrono::steady_clock::now();
    if (now - cached.at > std::chrono::milliseconds(250)) {
        cached.at = now;
        cached.visible = os_window_visible();
        cached.active = os_app_active();
        cached.reduced = ui_clock::reduce_motion();
        // The process gets the threshold first. The HID clock is
        // system-wide and can read hours on a machine nobody has sat at,
        // so a windowed run launched from a script or over ssh would
        // start life already paused -- and a diagnostic measuring the
        // backdrop (HANABI_IDLE_DIAG_SECS) would measure a still one
        // and call it fast. A real launch loses nothing: somebody just
        // launched it.
        cached.reader_idle =
            std::chrono::duration<double>(now - cached.started).count() >
                kBackdropReaderIdleSeconds &&
            os_reader_idle(kBackdropReaderIdleSeconds);
    }
    return background::backdrop_animating(preset, cached.reduced, cached.visible,
                                           cached.active, false,
                                           cached.reader_idle);
}

}  // namespace hanabi
