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
//
// The smoke rides the same pass now, for the opposite reason. The lamp
// moved because its picture was too coarse; the smoke is the default
// backdrop and its field is the dearest one on the CPU, so a frontmost
// window nobody was touching still spent most of a core on worker
// threads at fifteen fields a second -- invisible to the idle
// diagnostic, which only counted the main thread. The smoke's target
// keeps the CPU field's own texel grid rather than the backing size:
// this move is about who evaluates the field, not about changing the
// picture, and the same grid bilinear-upscaled is the same smoke.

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

// One smoke field's uniform block. The clock arrives as the turn the
// CPU evaluator derives from it (smoke.h), because a float holding
// seconds since whenever would lose the precision the lights move on.
struct SmokeParams {
    float window[4] = {};      // points w, h, backing scale, turn
    float canvas[4] = {};
    float accent[4] = {};
    float foreground[4] = {};
    float muted[4] = {};
};

// HANABI_SMOKE_GPU=0 keeps the worker-pool field, which is how the two
// get measured against each other.
bool smoke_enabled();
bool render_smoke(Target& target, int width, int height,
                  const SmokeParams& params);
Stats smoke_stats();

// The remaining per-pixel fields (northlight through the test card).
// Their target keeps each CPU field's texel grid and rate, like the
// smoke: the move changes who evaluates the scene, not its picture.
// Prepared figures arrive here rather than being re-derived, because
// birds, walkers and satellites landing somewhere else would make the
// fallback a different backdrop.
struct FieldParams {
    float window[4] = {};    // points w, h, scene, scrim
    float clock[4] = {};     // prepared phase, time, beach t, orbit t
    float input[4] = {};     // mouse x, y, inside, reduced motion
    float activity[4] = {};  // scroll, stream rate, deep drift y x2
    float base[4] = {};
    float foreground[4] = {};
    float accent[4] = {};
    float highlight[4] = {};
    float success[4] = {};
    float bubble[4] = {};
    float beach[4] = {};      // horizon, day, dusk, sun height
    float beach_sun[4] = {};  // x, y
    float beach_zenith[4] = {};
    float beach_horizon[4] = {};
    float birds[18][4] = {};
    float deep_offsets[128][4] = {};
    float walkers[3][4] = {};
    float satellites[5][4] = {};
};

// HANABI_FIELD_GPU=0 keeps the worker-pool fields for comparison.
bool field_enabled();
bool render_field(Target& target, int width, int height,
                  const FieldParams& params);
Stats field_stats();

void destroy(Target& target);
Stats stats();

}  // namespace hanabi::lava_gpu
