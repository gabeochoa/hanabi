#pragma once

// Pane zoom, as scripted commands:
//
//   pane_pinch x y delta [began|changed|ended|cancelled]
//                        one magnification event at a content point, through
//                        the same drain a trackpad's events take. The
//                        library's `pinch <delta>` can't name a pane, which
//                        is half of why the app has its own bridge (#657).
//   native_pinch x y delta [phase]
//                        the same event through AppKit, on the live window
//   native_pinch_gesture x y delta-per-tick ticks
//                        a whole gesture of small ticks through NSApp, at a
//                        trackpad's cadence. One command a tick would space
//                        the ticks by the harness instead, and a burst
//                        through the window server coalesces into one large
//                        delta -- either way the script stops resembling
//                        fingers, which is how a threshold that only ever
//                        saw 0.3 at once stayed unproven.
//   zoom_clock_advance <seconds>
//                        the test clock, so a script can wait out a cooldown
//                        or a portal without waiting
//   expect_pane_zoom_transition_now <live|none>
//                        whether a portal or crossfade stands this frame,
//                        with no retry -- suppressed and finished look the
//                        same half a second later
//   expect_pane_zoom <node,node|->
//                        the semantic path on screen, with the focus and the
//                        drawn root in the failure
//
// Included from e2e_commands.h, inside hanabi::e2e.

#include <cstdio>
#include <format>
#include <string>

#include "../pinch_bridge.h"
#include "pane_zoom_system.h"

inline int pinch_phase_of(const std::string& text, bool* ok) {
    *ok = true;
    if (text.empty() || text == "changed") return 1;
    if (text == "began") return 0;
    if (text == "ended") return 2;
    if (text == "cancelled") return 3;
    *ok = false;
    return 1;
}

struct HandlePanePinchCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        const bool gesture = cmd.is("native_pinch_gesture");
        const bool native = gesture || cmd.is("native_pinch");
        if (!native && !cmd.is("pane_pinch")) return;
        if (!cmd.has_args(gesture ? 4 : 3)) {
            cmd.fail(gesture ? "native_pinch_gesture requires x y "
                               "delta-per-tick ticks"
                             : "pane_pinch requires x y delta "
                               "[began|changed|ended|cancelled]");
            return;
        }
        bool ok = true;
        const int phase =
            gesture ? 1
                    : pinch_phase_of(cmd.has_args(4) ? cmd.arg(3) : "", &ok);
        if (!ok) {
            cmd.fail(
                std::format("pane_pinch: '{}' is not a phase", cmd.arg(3)));
            return;
        }
        const double x = std::strtod(cmd.arg(0).c_str(), nullptr);
        const double y = std::strtod(cmd.arg(1).c_str(), nullptr);
        const double delta = std::strtod(cmd.arg(2).c_str(), nullptr);
        if (native) {
            if (!hanabi_native_has_window() || !native_mode_on()) {
                cmd.fail(
                    "native_pinch needs `native_mode on` in a windowed run");
                return;
            }
            const int ticks =
                gesture ? (int) std::strtol(cmd.arg(3).c_str(), nullptr, 10)
                        : 0;
            if (gesture && (delta == 0.0 || ticks <= 0 || ticks > 200)) {
                cmd.fail(std::format(
                    "native_pinch_gesture: {} a tick for {} ticks isn't a "
                    "gesture",
                    delta, ticks));
                return;
            }
            const int posted =
                gesture ? hanabi::pinch_bridge::post_synthetic_gesture(
                              x, y, delta, ticks)
                        : hanabi::pinch_bridge::post_synthetic(x, y, delta,
                                                               phase, false);
            if (!posted) {
                cmd.fail(
                    "native_pinch: no window to post a magnification event to");
                return;
            }
            cmd.consume();
            return;
        }
        hanabi::pinch_bridge::Event event;
        event.delta = delta;
        event.phase = phase == 0   ? hanabi::pinch_bridge::Phase::Began
                      : phase == 2 ? hanabi::pinch_bridge::Phase::Ended
                      : phase == 3 ? hanabi::pinch_bridge::Phase::Cancelled
                                   : hanabi::pinch_bridge::Phase::Changed;
        event.x = x;
        event.y = y;
        event.time = hanabi::ui_clock::now_seconds();
        ecs::pane_pinch_injected().push_back(event);
        cmd.consume();
    }
};

struct HandleZoomClockCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("zoom_clock_advance")) return;
        if (!cmd.has_args(1) ||
            !hanabi::ui_clock::advance_test_offset(cmd.arg(0))) {
            cmd.fail("zoom_clock_advance requires <seconds>");
            return;
        }
        cmd.consume();
    }
};

struct HandleExpectPaneZoomCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        namespace M = ecs::model;
        if (cmd.is_consumed()) return;
        if (cmd.is("expect_pane_zoom_transition_now")) {
            if (!cmd.has_args(1) ||
                (cmd.arg(0) != "live" && cmd.arg(0) != "none")) {
                cmd.fail("expect_pane_zoom_transition_now requires <live|none>");
                return;
            }
            const ecs::AppComponent* app = app_component();
            const bool live = app != nullptr &&
                              app->paneZoom.transition.running(
                                  hanabi::ui_clock::now_seconds());
            if (live == (cmd.arg(0) == "live")) {
                cmd.consume();
                return;
            }
            cmd.fail(std::format(
                "pane zoom transition is {} this frame, expected {}",
                live ? "live" : "none", cmd.arg(0)));
            return;
        }
        if (!cmd.is("expect_pane_zoom")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_pane_zoom requires <node,node|->");
            return;
        }
        const ecs::AppComponent* app = app_component();
        std::string have = "-";
        int focus = -1;
        std::string shown;
        if (app != nullptr) {
            const M::PaneZoomPath path = M::effective_pane_zoom(*app);
            have.clear();
            for (const std::string& node : path.nodes)
                have += (have.empty() ? "" : ",") + node;
            if (have.empty()) have = "-";
            focus = app->focusedPane;
            shown = app->pane().selectedId;
            // Evidence a gate can count, for the windowed run especially.
            if (have == cmd.arg(0))
                std::printf(
                    "[pinch] expect path=%s focus=%d shown=%s panes=%d\n",
                    have.c_str(), focus, shown.c_str(), app->visiblePaneCount);
        }
        if (have == cmd.arg(0)) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(
            std::format("pane zoom is '{}', not '{}' (focus={} shown='{}')",
                        have, cmd.arg(0), focus, shown));
    }
};

// expect_pane_zoom_portal: the portal, in the presented drawable. The
// transition lasts the panel duration, which is too short for one command to notice the
// element and another to ask for pixels -- measured, that pair lost it --
// so this watches for the transition, asks for the drawable in the same
// frame, and reads the frame the loop serviced it from.
struct HandleExpectPaneZoomPortalCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    bool asked_ = false;
    ecs::model::LayoutRect portal_{};
    bool deeper_ = true;
    double progress_ = 0.0;
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        namespace M = ecs::model;
        if (cmd.is_consumed() || !cmd.is("expect_pane_zoom_portal")) return;
        const ecs::AppComponent* app = app_component();
        if (app == nullptr || app->backend_label != "mock" ||
            !hanabi_native_has_window()) {
            cmd.fail(
                "expect_pane_zoom_portal needs the offline mock in a real "
                "window");
            return;
        }
        if (!asked_) {
            const M::PaneZoomTransition& t = app->paneZoom.transition;
            if (!t.live || !t.has_snapshot()) {
                if (cmd.frames_alive < 240) {
                    cmd.retry();
                    return;
                }
                cmd.fail("no portal transition with a snapshot ever ran");
                return;
            }
            progress_ = t.progress(hanabi::ui_clock::now_seconds());
            const double eased = theme::motion::house(progress_);
            portal_ = M::pane_zoom_portal_rect(t.tile, t.workspace,
                                               t.deeper ? eased : 1.0 - eased);
            deeper_ = t.deeper;
            hanabi::resize_drive::request_drawable_pixels();
            asked_ = true;
            cmd.retry();
            return;
        }
        hanabi::resize_drive::DrawablePixels px;
        std::string why;
        if (!hanabi::resize_drive::take_drawable_pixels(px, why)) {
            if (!why.empty()) {
                cmd.fail("portal pixels: " + why);
                return;
            }
            cmd.retry();
            return;
        }
        asked_ = false;
        float cw = 0, ch = 0;
        hanabi_native_content_size(&cw, &ch);
        const double scale = cw > 0 ? px.w / cw : 1.0;
        // Distinct colours inside the portal and in a strip outside it. A
        // portal that covered the workspace with one flat rect, or a
        // snapshot that never reached the screen, can't produce both.
        const auto colours = [&](double x, double y, double w, double h) {
            std::size_t seen = 0;
            std::uint32_t last = 0xffffffffu;
            const int x0 = std::max(0, (int) (x * scale)),
                      y0 = std::max(0, (int) (y * scale));
            const int x1 = std::min(px.w, (int) ((x + w) * scale));
            const int y1 = std::min(px.h, (int) ((y + h) * scale));
            for (int yy = y0; yy < y1; yy += 3)
                for (int xx = x0; xx < x1; xx += 3) {
                    const std::size_t at = ((std::size_t) yy * px.w + xx) * 4;
                    const std::uint32_t c =
                        (std::uint32_t(px.rgba[at]) << 16) |
                        (std::uint32_t(px.rgba[at + 1]) << 8) | px.rgba[at + 2];
                    if (c != last) {
                        ++seen;
                        last = c;
                    }
                }
            return seen;
        };
        const std::size_t inside = colours(portal_.x + 8, portal_.y + 8,
                                           std::max(0.0, portal_.width - 16),
                                           std::max(0.0, portal_.height - 16));
        std::printf(
            "[pinch] portal deeper=%d rect=%.0f,%.0f %.0fx%.0f drawable=%dx%d "
            "colour_runs=%zu progress=%.3f\n",
            (int) deeper_, portal_.x, portal_.y, portal_.width, portal_.height,
            px.w, px.h, inside, progress_);
        std::fflush(stdout);
        if (cmd.has_args(1)) {
            // A PPM of the presented frame, for looking at the portal rather
            // than counting it. The mock-only gate above covers this too.
            std::FILE* out = std::fopen(cmd.arg(0).c_str(), "wb");
            if (out != nullptr) {
                std::fprintf(out, "P6\n%d %d\n255\n", px.w, px.h);
                for (std::size_t i = 0; i + 2 < px.rgba.size(); i += 4)
                    std::fwrite(&px.rgba[i], 1, 3, out);
                std::fclose(out);
            }
        }
        if (inside < 200) {
            cmd.fail(
                std::format("the portal holds only {} colour runs in the "
                            "presented drawable",
                            inside));
            return;
        }
        cmd.consume();
    }
};
