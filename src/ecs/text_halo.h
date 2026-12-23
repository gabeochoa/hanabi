#pragma once

// The canvas halo under bare metadata, without a GPU image per label.
//
// The reference names a 1.5pt shadow radius, and this was a blurred shadow
// at half that. A blurred shadow isn't a draw in this library, though: it's
// a raster. Every distinct line gets a mask texture and a blurred texture,
// the cache holds 64 lines, and the lines it evicts wait in a retired list
// until the next render pass -- so one frame's handles aren't bounded by the
// cache at all, they're bounded by however many distinct metadata labels
// the window happens to show. Six Multiplex cells over lava show more than
// Sokol's 256 image, view and sampler slots can hold beside the app's own
// textures, and a real window duly ran out: sg_make_image failing on labels
// a few dozen pixels wide, while scrolling kept minting new ones.
// afterhours_gaps.md #672 has the mechanism and the ask.
//
// So a halo here is one hard canvas copy under the glyphs, drawn from the
// font atlas every other label already shares. It backs the antialiased
// edge with canvas instead of whatever the backdrop is doing there, and it
// costs no handle however many labels a frame holds. It isn't the reference's
// soft spread, and it doesn't pretend to be: the ink doesn't need that
// spread to read, because transcript_metrics.h already moves it until it
// clears its contrast bar over the backdrop's own extremes. The halo was
// the quiet half of that pair, which is why dropping the blur is the right
// trade and rationing blurred labels per frame wouldn't have been -- a
// budget would give the first cells soft type and the rest plain, and the
// boundary would move as the reader scrolled.
//
// scripts/check_text_raster.py keeps blurred shadows, strokes and text
// effects out of src/ altogether. Strokes need saying separately: that
// cache's retired textures are never released at all (#672), and Hanabi
// only avoids them by never asking.

#include "ui_imports.h"

namespace ecs {

// `cfg` with the canvas halo. The caller decides whether a backdrop is
// drawing, because on the flat canvas there's nothing to back the ink
// against and a copy would only thicken it.
inline ComponentConfig& with_metadata_halo(ComponentConfig& cfg) {
    cfg.with_text_shadow(
        afterhours::ui::TextShadow::with_color(theme::canvas(), 0.0f, 0.0f));
    return cfg;
}

}  // namespace ecs
