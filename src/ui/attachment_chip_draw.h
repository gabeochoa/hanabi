#pragma once

// A file's own small picture, where there's no thumbnail to show.
//
// An image the client couldn't fetch still says it's an image, and a PDF
// doesn't wear the paperclip every attachment used to share. Drawn from
// primitives at the chip's 14pt slot, like the status shapes.

#include "attachment_chip.h"
#include "icons.h"
#include "theme.h"
#include "viewport.h"

namespace hanabi::attachment_chip {

inline void draw_icon(Kind kind, float cx, float cy, theme::Color c) {
    const float u = viewport::px(1.0f);
    const float t = 1.2f * u;
    const auto line = [&](float x1, float y1, float x2, float y2) {
        afterhours::draw_line_ex(afterhours::vec2{cx + x1 * u, cy + y1 * u},
                                 afterhours::vec2{cx + x2 * u, cy + y2 * u}, t,
                                 c);
    };
    const auto rect = [&](float x, float y, float w, float h) {
        line(x, y, x + w, y);
        line(x + w, y, x + w, y + h);
        line(x + w, y + h, x, y + h);
        line(x, y + h, x, y);
    };
    // The page most kinds share: an outline with its top corner folded.
    const auto page = [&] {
        line(-4.5f, -6.0f, 1.5f, -6.0f);
        line(1.5f, -6.0f, 4.5f, -3.0f);
        line(4.5f, -3.0f, 4.5f, 6.0f);
        line(4.5f, 6.0f, -4.5f, 6.0f);
        line(-4.5f, 6.0f, -4.5f, -6.0f);
        line(1.5f, -6.0f, 1.5f, -3.0f);
        line(1.5f, -3.0f, 4.5f, -3.0f);
    };
    switch (kind) {
        case Kind::Image:
            rect(-6.0f, -5.0f, 12.0f, 10.0f);
            afterhours::draw_ring_segment(cx - 3.0f * u, cy - 2.2f * u, 0.0f,
                                          1.1f * u, 0.0f, 360.0f, 16, c);
            line(-5.4f, 4.4f, -1.2f, 0.4f);
            line(-1.2f, 0.4f, 1.4f, 3.0f);
            line(1.4f, 3.0f, 3.2f, 1.2f);
            line(3.2f, 1.2f, 5.4f, 4.4f);
            return;
        case Kind::Pdf:
            // An outline page with its lines, in the chip's muted ink.
            // A filled band made the least important attachment in the
            // bubble the one with the most contrast.
            page();
            line(-2.4f, 0.4f, 2.4f, 0.4f);
            line(-2.4f, 3.0f, 1.2f, 3.0f);
            return;
        case Kind::Text:
            page();
            line(-2.4f, 0.0f, 2.4f, 0.0f);
            line(-2.4f, 2.6f, 2.4f, 2.6f);
            return;
        case Kind::Audio:
            line(2.5f, -6.0f, 2.5f, 3.5f);
            line(2.5f, -6.0f, -2.0f, -4.6f);
            afterhours::draw_ring_segment(cx - 0.4f * u, cy + 3.8f * u, 0.0f,
                                          2.4f * u, 0.0f, 360.0f, 20, c);
            return;
        case Kind::Video:
            rect(-6.0f, -4.6f, 12.0f, 9.2f);
            afterhours::draw_triangle(
                afterhours::vec2{cx - 1.6f * u, cy - 2.6f * u},
                afterhours::vec2{cx - 1.6f * u, cy + 2.6f * u},
                afterhours::vec2{cx + 2.6f * u, cy}, c);
            return;
        case Kind::Archive:
            rect(-5.4f, -3.4f, 10.8f, 8.4f);
            line(-6.2f, -3.4f, 6.2f, -3.4f);
            line(-6.2f, -5.6f, 6.2f, -5.6f);
            line(-6.2f, -5.6f, -6.2f, -3.4f);
            line(6.2f, -5.6f, 6.2f, -3.4f);
            line(-1.6f, -0.6f, 1.6f, -0.6f);
            return;
        case Kind::File:
            page();
            return;
    }
}

}  // namespace hanabi::attachment_chip
