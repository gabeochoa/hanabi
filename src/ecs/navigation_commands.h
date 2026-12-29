#pragma once

// Navigation, as scripted commands:
//
//   native_history_swipe x y finger-points-per-tick ticks
//                        a whole two-finger swipe through NSApp, small
//                        ticks at a trackpad's cadence, began through the
//                        lift. Positive points are fingers moving right.
//                        One large event would prove nothing about a
//                        tracker that has to lock an axis, accumulate and
//                        then commit on the lift, which is the same lesson
//                        the pinch script learned.
//   native_history_swipe_event x y finger-points [phase]
//                        one event, for a script that needs to look at the
//                        window partway through a gesture
//   native_mods down|up ctrl|shift|alt|cmd ...
//                        hold native modifiers across the commands that
//                        follow. `native_key` presses and releases its own
//                        modifiers over three frames, so nothing could
//                        script a chord whose whole meaning is that the
//                        modifier stays down.
//
// Included from e2e_commands.h, inside hanabi::e2e.

#include <format>
#include <string>

// history_swipe_bridge.h comes in at the top of e2e_commands.h: including
// it here would nest its namespace inside hanabi::e2e.

struct HandleNavigationCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("native_mods")) {
            if (!cmd.has_args(2) ||
                (cmd.arg(0) != "down" && cmd.arg(0) != "up")) {
                cmd.fail("native_mods requires down|up ctrl|shift|alt|cmd ...");
                return;
            }
            if (!hanabi_native_has_window() || !native_mode_on()) {
                cmd.fail(
                    "native_mods needs `native_mode on` in a windowed run");
                return;
            }
            unsigned mods = 0;
            for (std::size_t i = 1; cmd.has_args(i + 1); ++i) {
                if (cmd.arg(i) == "shift")
                    mods |= 1u;
                else if (cmd.arg(i) == "ctrl")
                    mods |= 2u;
                else if (cmd.arg(i) == "alt")
                    mods |= 4u;
                else if (cmd.arg(i) == "cmd")
                    mods |= 8u;
                else {
                    cmd.fail("native_mods: '" + cmd.arg(i) +
                             "' isn't a modifier");
                    return;
                }
            }
            if (cmd.arg(0) == "down")
                hanabi_native_mods_down(mods);
            else
                hanabi_native_mods_up(mods);
            cmd.consume();
            return;
        }

        const bool gesture = cmd.is("native_history_swipe");
        if (!gesture && !cmd.is("native_history_swipe_event")) return;
        if (!cmd.has_args(gesture ? 4 : 3)) {
            cmd.fail(gesture ? "native_history_swipe requires x y "
                               "finger-points-per-tick ticks"
                             : "native_history_swipe_event requires x y "
                               "finger-points [began|changed|ended|cancelled]");
            return;
        }
        if (!hanabi_native_has_window() || !native_mode_on()) {
            cmd.fail(
                "a native history swipe needs `native_mode on` in a "
                "windowed run");
            return;
        }
        const double x = std::strtod(cmd.arg(0).c_str(), nullptr);
        const double y = std::strtod(cmd.arg(1).c_str(), nullptr);
        const double delta = std::strtod(cmd.arg(2).c_str(), nullptr);
        int posted = 0;
        if (gesture) {
            const int ticks =
                static_cast<int>(std::strtol(cmd.arg(3).c_str(), nullptr, 10));
            if (delta == 0.0 || ticks <= 0 || ticks > 200) {
                cmd.fail(std::format(
                    "native_history_swipe: {} points a tick for {} ticks isn't "
                    "a gesture",
                    delta, ticks));
                return;
            }
            posted = hanabi::history_swipe_bridge::post_synthetic_gesture(
                x, y, delta, ticks);
        } else {
            bool ok = true;
            const int phase =
                pinch_phase_of(cmd.has_args(4) ? cmd.arg(3) : "", &ok);
            if (!ok) {
                cmd.fail(std::format(
                    "native_history_swipe_event: '{}' is not a phase",
                    cmd.arg(3)));
                return;
            }
            posted = hanabi::history_swipe_bridge::post_synthetic(x, y, delta,
                                                                  phase);
        }
        if (!posted) {
            cmd.fail(
                "native history swipe: no window to post a scroll event to");
            return;
        }
        cmd.consume();
    }
};
