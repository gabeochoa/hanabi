#pragma once

// The lava lamp as a real fragment shader, in a pass Hanabi owns.
//
// Afterhours still can't take user shader text or a uniform block
// (afterhours_gaps.md #616 and #617), and that fact used to end the
// conversation here. It doesn't have to. Hanabi owns the sokol
// translation unit (src/sokol_impl.mm) and every frame loop in the app,
// so a sokol offscreen pass can run before the UI's own pass opens,
// evaluate the lamp once per backing pixel, and hand the shell an
// ordinary texture to sample 1:1. Nothing in the library changes, and
// no library state is reached around: the pass goes through sokol's
// public sg_* API, between frames, where an offscreen pass belongs.
//
// The one route that is NOT available is worth naming, because it's the
// obvious one. A direct sg_draw inside an on_draw_bg callback can't
// interleave with the UI, since sokol_gl records its vertices and
// uploads them once per frame -- flushing it mid-frame strands every
// vertex recorded after the flush. Rendering ahead of the frame into a
// texture keeps the existing draw order, clipping, corner patches and
// per-palette surfaces exactly as they were.
//
// The CPU evaluator stays. It's the fallback when the shader won't
// compile or a palette first appears mid-frame, it's what the budget
// test measures, and the shader's arithmetic is held to it.

#include <cstdint>

namespace hanabi::lava_gpu {

// More cells than a 5120x2880-point window asks about. A window beyond
// this keeps the CPU field rather than a lamp with blobs missing.
inline constexpr int kMaxBlobs = 288;

// The uniform block #617 says the library can't carry. Laid out in
// float4s because that's what MSL wants, and the C++ side says so with
// the same shape rather than with padding nobody can see.
struct Params {
    float window[4] = {};      // points w, h, intensity, foreground luminance
    float background[4] = {};  // the pane's ground, rgba
    float counts[4] = {};      // blobs, then nothing
    struct Blob {
        float cell_pos[4] = {};  // cell x, cell y, centre x, centre y
        float shape[4] = {};     // stretch, reach, lamp r, lamp g
        float lamp[4] = {};      // lamp b, then nothing
    } blobs[kMaxBlobs];
};

struct Target {
    std::uint32_t image = 0;
    std::uint32_t color_view = 0;
    std::uint32_t texture_view = 0;
    std::uint32_t sampler = 0;
    int width = 0;
    int height = 0;
};

struct Stats {
    std::uint64_t renders = 0;
    std::uint64_t failures = 0;
    int last_width = 0;
    int last_height = 0;
    bool compiled = false;
};

// Whether the pass may run at all. HANABI_LAVA_GPU=0 keeps the CPU
// field, which is how the two get photographed against each other.
bool enabled();

// Render one lamp into `target` at backing-pixel size, recreating the
// target when the size moved. The caller guarantees no pass is open.
// False means the shader or the target wouldn't build, and the shell
// keeps whatever field it already had.
bool render(Target& target, int width, int height, const Params& params);

void destroy(Target& target);
Stats stats();

}  // namespace hanabi::lava_gpu
