#pragma once

// Reading a themed tab back off the frame the renderer presented:
//
//   expect_tab_stripe_join
//
// Geometry by widget name can't say any of what went wrong here. The stripe
// was thick diagonal lines whose caps stood a point above the tab and two
// below the five-point band, it crossed the rounded corners because a line
// doesn't know where a chip ends, and the focus ring ran straight across the
// seam the selected tab's feet were trying to merge into. Every rect in the
// tree was correct throughout, so the regression has to read pixels.
//
// The command finds `tab_active` rather than taking coordinates, then reads
// luminance relative to that rect: a bright band inside its top five points
// with dark gaps in it, nothing bright in the rows the band is fenced by or
// in its corner pixels, and a seam that's dark under the tab while the ring
// is still bright beside it. That last pair matters together -- a ring that
// simply stopped drawing would pass the first half on its own. Any failure
// prints every measurement, because "the stripe is wrong" isn't a diagnosis.
//
// It wants a dark fixture with the backdrop off. Luminance thresholds over a
// moving shader would be a flake with extra steps, and the script that uses
// this says so where it sets the state up.
//
// Included from e2e_commands.h, inside hanabi::e2e, because it needs
// built_last_frame() and the give-up frame beside it.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <optional>
#include <string>

struct HandleExpectTabStripeJoinCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    std::uint64_t ticket_ = 0;
    int ticketLine_ = -1;

    void for_each_with(afterhours::Entity& e,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_tab_stripe_join")) return;
        if (cmd.seen_render < 0) {
            cmd.seen_render = 0;
            cmd.retry();
            return;
        }
        if (ticketLine_ != cmd.line_number) {
            ticketLine_ = cmd.line_number;
            ticket_ = hanabi::latency::request_frame();
            cmd.retry();
            return;
        }
        const hanabi::latency::Frame* frame = hanabi::latency::frame_for(ticket_);
        std::optional<RectangleType> box;
        for (const auto& ent :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!ent || !ent->has<afterhours::ui::UIComponentDebug>() ||
                ent->get<afterhours::ui::UIComponentDebug>().name() != "tab_active" ||
                !built_last_frame(ent->id))
                continue;
            box = afterhours::testing::ui_commands::get_screen_rect(*ent);
        }
        std::string why = "no frame came back from the renderer";
        if (frame != nullptr && !box) why = "no rendered tab_active";
        if (frame != nullptr && box) {
            const int scale = std::max(1, afterhours::graphics::render_scale());
            const int x = static_cast<int>(std::lround(box->x)) * scale;
            const int y = static_cast<int>(std::lround(box->y)) * scale;
            const int w = static_cast<int>(std::lround(box->width)) * scale;
            const int h = static_cast<int>(std::lround(box->height)) * scale;
            const auto luma = [&](int px, int py) {
                if (px < 0 || py < 0 || px >= frame->width || py >= frame->height)
                    return 0;
                return static_cast<int>(
                    frame->luma[static_cast<std::size_t>(py) * frame->width + px]);
            };
            const auto brightest = [&](int a, int b, int row) {
                int out = 0;
                for (int px = a; px < b; ++px) out = std::max(out, luma(px, row));
                return out;
            };
            const auto darkest = [&](int a, int b, int row) {
                int out = 255;
                for (int px = a; px < b; ++px) out = std::min(out, luma(px, row));
                return out;
            };
            // The middle of the tab, away from both corners and from the
            // status mark and close disc lower down.
            const int mid_a = x + 24 * scale, mid_b = x + w - 24 * scale;
            const int above = std::max(brightest(x + scale, x + w - scale, y - 2 * scale),
                                       brightest(x + scale, x + w - scale, y - scale));
            const int below = std::max(
                brightest(x + scale, x + w - scale, y + 5 * scale),
                brightest(x + scale, x + w - scale, y + 6 * scale));
            int band_dark = 0, band_bright = 255;
            for (int row = 0; row < 5; ++row) {
                band_dark = std::max(band_dark, darkest(mid_a, mid_b, y + row * scale));
                band_bright =
                    std::min(band_bright, brightest(mid_a, mid_b, y + row * scale));
            }
            const int corners = std::max(luma(x, y), luma(x + w - scale, y));
            const int seam = std::max(brightest(mid_a, mid_b, y + h),
                                      brightest(mid_a, mid_b, y + h + scale));
            const int ring = std::max(brightest(x - 60 * scale, x - 20 * scale, y + h),
                                      brightest(x + w + 20 * scale,
                                                x + w + 60 * scale, y + h));
            why = std::format(
                "tab {}x{} at {},{}: above={} below-band={} band brightest-row={} "
                "darkest-row={} corners={} seam-under-tab={} ring-beside={}",
                w / scale, h / scale, x / scale, y / scale, above, below,
                band_bright, band_dark, corners, seam, ring);
            if (above < 90 && below < 90 && band_bright > 110 && band_dark < 90 &&
                corners < 90 && seam < 90 && ring > 110) {
                ticketLine_ = -1;
                cmd.consume();
                return;
            }
        }
        (void)e;
        // frames_alive rather than the within:: budget: that table only
        // advances for a command carrying within=, and this one would
        // retry into the runner's generic timeout and lose its numbers.
        if (cmd.frames_alive < kGiveUpFrame) {
            ticket_ = hanabi::latency::request_frame();
            cmd.retry();
            return;
        }
        ticketLine_ = -1;
        within::fail_terminal(cmd, "expect_tab_stripe_join: " + why);
    }
};
