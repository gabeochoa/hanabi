#pragma once

// The globe before a web link, drawn once into a small texture.
//
// The reference's is colour emoji, and colour emoji is a library ceiling
// (afterhours_gaps.md #627): no colour-glyph table, no RGBA atlas. An
// inline object doesn't need either. It's a priced box the wrapper keeps
// with the words after it, and the provider hands back this texture, so
// the disc is painted here instead, the way the emoji reads: a pale
// face with the meridians and parallels in a strong blue over it. The
// first version had that backwards, a pale blue sea under a white wire,
// and at fifteen points the bilinear sample averaged the two into a
// solid white circle. Fewer lines, thicker, and far enough from the
// face to survive being shrunk. Antialiased by supersampling because
// the primitive layer won't do it for a shape this small.

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

#include <afterhours/src/plugins/ui/inline_objects.h>

#include "../util/autorelease.h"
#include "decode_to_fit.h"
#include "md_spans.h"

namespace hanabi::link_globe {

inline void ensure_registered() {
    static const bool once = [] {
        afterhours::ui::InlineObjectEntry entry;
        entry.width_em = md::kLinkGlobeWidthEm;
        entry.texture = []() -> std::optional<afterhours::ui::InlineTexture> {
            static TextureType tex{};
            static bool tried = false;
            if (!tried) {
                tried = true;
                // Sixty-four pixels for a disc that draws near fifteen:
                // the bilinear sample does the antialiasing, and a retina
                // window still has more than it needs. The disc sits left
                // in its box, because the box also holds the gap before
                // the link's words -- a real gap now, about 3.5pt at
                // 15pt type, where a near-full-bleed disc left one.
                constexpr int kSide = 64;
                constexpr double kCx = 26.0, kCy = 32.0, kR = 25.0;
                std::vector<unsigned char> px(
                    static_cast<std::size_t>(kSide) * kSide * 4, 0);
                const auto lerp = [](double a, double b, double t) {
                    return a + (b - a) * t;
                };
                for (int y = 0; y < kSide; ++y)
                    for (int x = 0; x < kSide; ++x) {
                        double cover = 0.0, line = 0.0;
                        for (int sy = 0; sy < 4; ++sy)
                            for (int sx = 0; sx < 4; ++sx) {
                                const double dx =
                                    (x + (sx + 0.5) / 4.0 - kCx) / kR;
                                const double dy =
                                    (y + (sy + 0.5) / 4.0 - kCy) / kR;
                                if (dx * dx + dy * dy > 1.0) continue;
                                cover += 1.0;
                                // Meridians as ellipses, parallels as the
                                // chords they are, and the rim itself.
                                const double rim =
                                    std::abs(std::sqrt(dx * dx + dy * dy) - 1.0);
                                bool wire = rim < 0.07 || std::abs(dx) < 0.055 ||
                                            std::abs(dy) < 0.055;
                                wire = wire ||
                                       std::abs(dx * dx / (0.55 * 0.55) +
                                                dy * dy - 1.0) < 0.13 ||
                                       std::abs(std::abs(dy) - 0.55) < 0.055;
                                if (wire) line += 1.0;
                            }
                        if (cover == 0.0) continue;
                        const double t = line / cover;
                        const std::size_t at =
                            (static_cast<std::size_t>(y) * kSide + x) * 4;
                        // Pale face to blue wire.
                        px[at] = static_cast<unsigned char>(lerp(222, 24, t));
                        px[at + 1] =
                            static_cast<unsigned char>(lerp(238, 104, t));
                        px[at + 2] =
                            static_cast<unsigned char>(lerp(250, 196, t));
                        px[at + 3] = static_cast<unsigned char>(
                            std::lround(cover / 16.0 * 255.0));
                    }
                const hanabi::AutoreleaseFrame pool;
                tex = afterhours::metal_texture_detail::
                    load_texture_from_pixels(px.data(), kSide, kSide);
                hanabi::decode_to_fit::detail::reject_if_unsamplable(tex);
            }
            if (tex.width <= 0.0f) return std::nullopt;
            return afterhours::ui::InlineTexture{
                tex, {0.0f, 0.0f, tex.width, tex.height}};
        };
        afterhours::ui::register_inline_object(md::kLinkGlobeKey,
                                               std::move(entry));
        return true;
    }();
    (void)once;
}

}  // namespace hanabi::link_globe
