#pragma once

// The window bed, and the shapes that stand on it.
//
// One backdrop geometry runs unbroken in window coordinates through the
// outer frame, the gutters and the pane bodies, in each surface's own
// palette. The frame and gutters wear the bed colour at 30% over the
// chrome field; a pane body shows its field plain; the sidebar wears its
// derived ground over its own un-veiled field, and the tab rail and
// composer are solid, so nothing there moves. With the backdrop off the
// bed is flat and exact, which is the arm the probes check.
//
// Cards clip to a 13pt continuous corner in the reference. Afterhours
// clips rectangles, not corners, so the corner is cut the other way:
// the content draws square and this file paints the backdrop back over
// the part of each corner square that lies outside the curve. The
// backdrop is a texture in window coordinates, so the patch is the same
// smoke that was there before the card covered it.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "../lava_gpu.h"
#include "../settings.h"
#include "../backdrop_activity.h"
#include "../frame_activity.h"
#include "../ui/background_render.h"
#include "../ui/decode_to_fit.h"
#include "../util/gpu_mem.h"
#include "../ui/smoke.h"
#include "../ui/theme.h"
#include "../util/prof.h"
#include "../util/click_sweep.h"
#include "background_pane.h"
#include "ui_clock.h"
#include "ui_imports.h"

namespace ecs::shell {

inline std::string& thread_id() {
    static std::string id;
    return id;
}

inline hanabi::background::Preset preset() { return background_pane::preset(); }
inline bool backdrop_on() { return preset() != hanabi::background::Preset::Off; }
inline bool smoke_on() { return preset() == hanabi::background::Preset::Smoke; }

inline float strip_height(bool mini = false) {
    if (mini) return theme::geometry::tabs::mini::kStripHeight;
    return backdrop_on() ? theme::geometry::tabs::kStripHeightOverBackdrop
                         : theme::geometry::tabs::kStripHeight;
}

// The palette one backdrop surface draws in, captured where the surface
// is built.
//
// A window doesn't have one field in the reference. The bed and the
// sidebar draw the chrome palette, every chat pane draws its own, and
// Settings draws chrome again -- the geometry and the clock are shared,
// so the blobs don't move at a boundary, only their colours do. This
// struct is that surface's colours as values, because a draw closure
// runs long after the pane's scope has ended and anything it read from
// theme:: then would be the chrome palette wearing the pane's name.
struct FieldPalette {
    theme::Rgb canvas, stripe, tab_ink, stamp;
    theme::Rgb highlight, attention, success, user;
    bool dark = true;
    std::string theme_name;
    bool operator==(const FieldPalette&) const = default;
};

inline FieldPalette palette_of(const theme::Tokens& tokens) {
    const auto& ro = tokens.resolved.roles;
    const auto& declared = tokens.resolved.declared;
    return {ro.canvas, ro.stripe, ro.tab_ink, ro.stamp,
            declared.highlight, declared.warning, declared.success, ro.user,
            tokens.resolved.dark, tokens.name != nullptr ? tokens.name : ""};
}
inline FieldPalette active_palette() { return palette_of(theme::active_tokens()); }
inline FieldPalette chrome_palette() { return palette_of(theme::chrome_tokens()); }

namespace detail {

// What a field is of, apart from its clock and its palette: the size it
// was rendered for and the preset's own settings. The clock isn't here
// -- it moves every frame, and a cache key that moves every frame is
// just a string built every frame. A thread is here only for the scenes
// that seed from one; the lamp and the smoke serve every thread from one
// clock, so focusing another conversation can't move them.
struct FieldIdentity {
    float win_w = 0, win_h = 0, scale = 1;
    bool reduced = false;
    hanabi::background::Preset preset = hanabi::background::Preset::Off;
    std::string thread, dim, colour;
    bool operator==(const FieldIdentity&) const = default;
};

struct FieldEntry {
    FieldPalette palette;
    TextureType tex{};
    int w = 0, h = 0;
    std::uint32_t frame = 0;
    bool frame_decided = false;
    // Replaced last frame; destroyed on a later frame, never while a
    // draw queued against it might still be waiting for the flush.
    TextureType retired{};
    // The lava lamp's own target when the GPU pass made this field.
    // `tex` points at it while gpu_live, so drawing never has to know,
    // and the target is retired beside the texture it replaces.
    hanabi::lava_gpu::Target gpu;
    hanabi::lava_gpu::Target retired_gpu;
    bool gpu_live = false;
    std::optional<hanabi::background::FieldJob> gpu_job;
    bool gpu_dirty = false;
    // This identity's lamp wouldn't fit or build on the GPU. The CPU
    // field owns it until the identity moves.
    bool gpu_refused = false;
    FieldIdentity identity;
    std::uint64_t identity_seq = 0;
    double requested_time = -1.0;
    double last_seen = 0.0;
};

struct FieldCache {
    std::vector<FieldEntry> entries;
    std::uint64_t next_seq = 0;
    std::uint32_t prepared_frame = 0;
    bool frame_prepared = false;
    float last_win_w = 0.0f, last_win_h = 0.0f;
    double size_changed_at = -1.0;
};

inline FieldCache& field_cache() {
    static FieldCache t;
    return t;
}

// The pool lives for the process and only starts when a windowed frame
// first asks for a field, so a headless capture doesn't carry threads it
// never uses.
inline hanabi::background::FieldWorker*& field_worker_slot() {
    static hanabi::background::FieldWorker* worker = nullptr;
    return worker;
}
inline hanabi::background::FieldWorker& field_worker() {
    auto*& worker = field_worker_slot();
    if (worker == nullptr) worker = new hanabi::background::FieldWorker();
    return *worker;
}
inline void recycle_field(std::vector<unsigned char> buffer) {
    if (auto* worker = field_worker_slot()) worker->recycle(std::move(buffer));
}

inline bool shader_field(hanabi::background::Preset p) {
    using P = hanabi::background::Preset;
    return p == P::Northlight || p == P::DeepCurrent || p == P::Fogline ||
           p == P::TidalReef || p == P::SilkLoom || p == P::Flock ||
           p == P::Beach || p == P::Orbit || p == P::TestCard;
}

inline void install_field(FieldEntry& entry,
                          hanabi::background::FieldPixels made) {
    const hanabi::AutoreleaseFrame pool;
    hanabi::prof::Scope _p("backdrop.upload");
    if (entry.gpu_live) {
        if (entry.retired_gpu.image != 0)
            hanabi::lava_gpu::destroy(entry.retired_gpu);
        entry.retired_gpu = entry.gpu;
        entry.gpu = {};
        entry.gpu_live = false;
        entry.tex = TextureType{};
        entry.w = entry.h = 0;
    }
    if (entry.tex.img_id != 0 && entry.w == made.w && entry.h == made.h) {
        // The texture keeps its ids (afterhours_gaps.md #618). Making a
        // new one a frame would cycle the image and sampler pools at the
        // display's cadence, which is why this waited for the API.
        if (afterhours::update_texture_rgba(entry.tex, made.pixels)) {
            recycle_field(std::move(made.pixels));
            return;
        }
    }
    TextureType tex = afterhours::load_texture_from_rgba(made.pixels.data(),
                                                         made.w, made.h);
    hanabi::decode_to_fit::detail::reject_if_unsamplable(tex);
    if (tex.img_id == 0) return;
    if (entry.retired.img_id != 0) afterhours::unload_texture(entry.retired);
    entry.retired = entry.tex;
    entry.tex = tex;
    entry.w = made.w;
    entry.h = made.h;
    recycle_field(std::move(made.pixels));
}

// Once a frame, before any surface reads a texture: retired textures go,
// the size's stillness is noted, and every field the pool finished lands
// in its own palette's texture. A field that arrived for an identity the
// window has left -- another preset, a settled new size -- is dropped
// rather than shown for a frame.
inline void prepare_frame(FieldCache& cache, std::uint32_t frame,
                          float winW, float winH, double now) {
    if (cache.frame_prepared && cache.prepared_frame == frame) return;
    cache.frame_prepared = true;
    cache.prepared_frame = frame;
    for (FieldEntry& entry : cache.entries) {
        if (entry.retired.img_id != 0 || entry.retired_gpu.image != 0) {
            const hanabi::AutoreleaseFrame pool;
            if (entry.retired.img_id != 0) afterhours::unload_texture(entry.retired);
            entry.retired = TextureType{};
            hanabi::lava_gpu::destroy(entry.retired_gpu);
        }
    }
    if (winW != cache.last_win_w || winH != cache.last_win_h) {
        // The first size a window has isn't a resize in flight.
        const bool first = cache.last_win_w <= 0.0f;
        cache.last_win_w = winW;
        cache.last_win_h = winH;
        cache.size_changed_at = first ? now - 1.0 : now;
    }
    if (hanabi::ui_clock::headless_run() && !hanabi::click_sweep::enabled())
        return;
    while (auto made = field_worker().take()) {
        for (FieldEntry& entry : cache.entries) {
            if (entry.identity_seq != made->identity) continue;
            install_field(entry, std::move(*made));
            hanabi::prof::tick("smoke.installed");
            break;
        }
    }
}

// One palette's backdrop field, moving at its own cadence. The
// lava lamp, smoke and every other per-pixel field are fragment
// shaders in a pass of Hanabi's own (src/lava_gpu.h), evaluated before
// the frame opens -- the lamp at the window's backing size, the rest
// on their CPU fields' own texel grids. Primitive scenes and shader
// fallbacks keep a field at the texel size they can afford, evaluated off
// the frame thread and bilinear-upscaled, with each texture rewritten
// in place now that updates exist. A window holds one texture per palette in
// use -- chrome, plus a themed pane's own where one differs -- and
// every texture samples the same window coordinates on the same clock,
// so the field's geometry never restarts at a pane. The frame policy
// wakes for it through the backdrop signal; backdrop_activity.h is the
// one answer both sides read.
//
// A window where every pane wears a different theme does pay for a field
// apiece, where the reference pays a clipped GPU surface apiece. The
// pool keeps one waiting slot per palette, so a machine that can't keep
// up moves every lamp a little late rather than starving the last pane,
// and the UI's own frame never waits for any of them.
//
// Four rules keep it from eating frames, or the process:
//
//   One texture per palette per frame. The decision happens on the
//   frame's first draw of that palette and every later draw reuses it.
//   Regenerating mid-frame -- a clock step crossing while corners were
//   still being cut -- destroyed the texture the bed had already
//   queued, and sokol aborted the whole app at the flush ("view no
//   longer alive", measured on the first frame and inside almost every
//   resize).
//
//   No new field while the size is moving. The existing ones stretch
//   over the new window (draw_field samples by fraction, so they stay
//   unbroken), and rendering resumes once the size has held still for a
//   beat. Keying the cache on the exact size used to re-evaluate the
//   whole CPU field for every pixel of a drag: about 14 ms of a 16 ms
//   live-resize frame. A sidebar fold doesn't move the window, so the
//   fields keep moving through one and never regenerate for it.
//
//   The fields are evaluated off the frame thread. A windowed frame
//   only ever uploads pixels that are already made; it draws the
//   previous field while the next one cooks. A palette's first texture
//   and every headless capture stay synchronous, because neither has an
//   old texture to draw or a later frame to catch up in. The click
//   sweep is the one headless run that takes the windowed path: it has
//   later frames, and charging a tab switch for a synchronous field the
//   real app cooks off-thread would measure the harness, not the click.
//
//   The field has its own rate, whatever the frames are doing
//   (hanabi::backdrop_field_due). The frame policy alone can't hold
//   this, because a scroll or a streaming turn earns Active for its own
//   reasons and this used to request a field on every one of those
//   frames -- ten milliseconds of smoke on the workers, sixty times a
//   second, for steps of a quarter of a texel. A first texture and an
//   identity change bypass the rate, since both are a picture that's
//   wrong rather than late, and so does a headless run, whose clock is
//   pinned or stepped by a script that means it. The lamp's GPU pass
//   isn't capped here at all: render_gpu_entry advances its clock on
//   every frame the window draws anyway, because a fragment shader
//   isn't the core this was burning.
inline FieldEntry* field_entry(float winW, float winH,
                               const FieldPalette& palette) {
#if defined(AFTER_HOURS_USE_METAL)
    FieldCache& cache = field_cache();
    const std::uint32_t frame =
        afterhours::graphics::metal_detail::g_frame_index;
    const double now = hanabi::ui_clock::now_seconds();
    prepare_frame(cache, frame, winW, winH, now);
    FieldEntry* entry = nullptr;
    for (FieldEntry& e : cache.entries)
        if (e.palette == palette) entry = &e;
    if (entry == nullptr) {
        // Bounded, the way the theme memo is: a reader cycling themes
        // shouldn't keep every field they ever looked at, and
        // util/gpu_mem.h counts these against Sokol's pools. Entries this
        // frame already drew stay, because their textures are queued --
        // which used to be where the bound stopped being one. A window
        // showing more palettes than the cap in a single frame erased
        // nothing and then added anyway, one field per palette, each with
        // a retired texture beside it. Past the cap a surface draws its
        // flat canvas instead, the way it already does when no field has
        // arrived yet.
        if (cache.entries.size() >= hanabi::gpu::kMaxBackdropFields) {
            const hanabi::AutoreleaseFrame pool;
            std::erase_if(cache.entries, [&](FieldEntry& e) {
                if (e.frame_decided && e.frame == frame) return false;
                if (e.gpu_live) hanabi::lava_gpu::destroy(e.gpu);
                else if (e.tex.img_id != 0) afterhours::unload_texture(e.tex);
                if (e.retired.img_id != 0) afterhours::unload_texture(e.retired);
                hanabi::lava_gpu::destroy(e.retired_gpu);
                return true;
            });
            if (cache.entries.size() >= hanabi::gpu::kMaxBackdropFields)
                return nullptr;
        }
        cache.entries.push_back(FieldEntry{});
        entry = &cache.entries.back();
        entry->palette = palette;
        entry->identity_seq = ++cache.next_seq;
    }
    if (entry->frame_decided && entry->frame == frame)
        return entry->tex.img_id != 0 ? entry : nullptr;
    entry->frame = frame;
    entry->frame_decided = true;
    entry->last_seen = now;

    const bool headless = hanabi::ui_clock::headless_run();
    constexpr double kSizeSettleSeconds = 0.15;
    const bool settling = !headless && entry->tex.img_id != 0 &&
                          now - cache.size_changed_at < kSizeSettleSeconds;
    if (settling) return entry;

    const bool reduced = hanabi::ui_clock::reduce_motion();
    const auto chosen = preset();
    const bool shared = chosen == hanabi::background::Preset::Lava ||
                        chosen == hanabi::background::Preset::Smoke;
    const FieldIdentity identity{
        winW, winH, afterhours::graphics::metal_detail::dpi_scale(), reduced,
        chosen, shared ? std::string() : thread_id(),
        Settings::get().get_background_dim(),
        Settings::get().get_background_color()};
    const bool identity_changed = !(identity == entry->identity);
    if (identity_changed) {
        entry->identity = identity;
        entry->identity_seq = ++cache.next_seq;
        entry->gpu_refused = false;
    }

    const double time = reduced ? 0.0 : now;
    const bool due =
        entry->tex.img_id == 0 || identity_changed ||
        (time != entry->requested_time &&
         (headless || (hanabi::backdrop_moving() &&
                       hanabi::backdrop_field_due(time, entry->requested_time))));
    if (!due) return entry->tex.img_id != 0 ? entry : nullptr;
    entry->requested_time = time;

    hanabi::background::FieldJob job;
    job.preset = chosen;
    job.palette = {palette.canvas, palette.stripe, palette.tab_ink,
                   palette.stamp, palette.dark};
    job.win_w = winW;
    job.win_h = winH;
    job.time = time;
    job.scale = identity.scale;
    job.identity = entry->identity_seq;
    if (job.preset != hanabi::background::Preset::Smoke) {
        auto u = background_pane::uniforms(
            LayoutComponent::Rect{0.0f, 0.0f, winW, winH}, -1.0f, -1.0f,
            true, reduced, 0, false, 0.0f, 0.0f, identity.thread, 0.0f);
        u.time = static_cast<float>(time);
        // The surface's own colours, over whatever the active palette
        // happened to be when the draw ran.
        const auto rgba = [](theme::Rgb c) {
            return hanabi::background::Rgba{static_cast<float>(c.r),
                                            static_cast<float>(c.g),
                                            static_cast<float>(c.b), 1.0f};
        };
        u.background = rgba(palette.canvas);
        u.foreground = rgba(palette.tab_ink);
        u.accent = rgba(palette.stripe);
        u.highlight = rgba(palette.highlight);
        u.attention = rgba(palette.attention);
        u.success = rgba(palette.success);
        u.bubble = rgba(palette.user);
        u.light = !palette.dark;
        if (chosen == hanabi::background::Preset::Lava &&
            palette.theme_name == "win95") {
            // That theme's lamp is cerulean and hill-green clouded with
            // white, where its navy slots drew one murky lamp on a white
            // window. Only the three slots the lamp mixes move; the
            // ground and both inks stay the pane's.
            u.accent = {0x38 / 255.0f, 0xBE / 255.0f, 0xEB / 255.0f, 1.0f};
            u.highlight = {0x6F / 255.0f, 0xC2 / 255.0f, 0x4A / 255.0f, 1.0f};
            u.attention = {1.0f, 1.0f, 1.0f, 1.0f};
        }
        const auto dim =
            hanabi::background::dim_from_key(Settings::get().get_background_dim());
        u.lava_intensity_value = hanabi::background::lava_intensity(dim);
        job.scene = hanabi::background::scene_for(job.preset, u);
        job.base = rgba(palette.canvas);
        job.scrim = chosen == hanabi::background::Preset::Solid
                        ? 0.0f
                        : hanabi::background::scrim_alpha(dim);
        ++background_pane::state().paints;
        background_pane::state().lastPrimitives =
            hanabi::background::primitive_count(job.scene);
    }
    if (!entry->gpu_refused &&
        ((chosen == hanabi::background::Preset::Lava &&
          hanabi::lava_gpu::enabled()) ||
         (chosen == hanabi::background::Preset::Smoke &&
          hanabi::lava_gpu::smoke_enabled()) ||
         (shader_field(chosen) && hanabi::lava_gpu::field_enabled()))) {
        // The pass that makes this runs before the next frame opens,
        // so this frame draws the field it already has. A palette that
        // appears out of nowhere gets one synchronous CPU field rather
        // than a flat pane, and the shader replaces it a frame later.
        // That one field is the only smoke the CPU evaluates in a
        // windowed run: the worker pool used to make fifteen of them a
        // second, which was most of a core for a window at rest.
        entry->gpu_job = job;
        entry->gpu_dirty = true;
        if (entry->tex.img_id != 0) return entry;
        hanabi::prof::tick("backdrop.gpu_cpu_fallback");
        install_field(*entry, hanabi::background::render_field(std::move(job)));
        return entry->tex.img_id != 0 ? entry : nullptr;
    }
    entry->gpu_job.reset();
    if (entry->tex.img_id == 0 || (headless && !hanabi::click_sweep::enabled())) {
        hanabi::prof::tick("smoke.sync_regen");
        install_field(*entry, hanabi::background::render_field(std::move(job)));
        return entry->tex.img_id != 0 ? entry : nullptr;
    }
    hanabi::prof::tick("smoke.async_regen");
    field_worker().request(std::move(job));
    return entry;
#else
    (void)winW;
    (void)winH;
    (void)palette;
    return nullptr;
#endif
}

// One lamp's uniform block, from the same prepared inputs the CPU
// field would have evaluated.
inline bool lava_params(const hanabi::background::FieldJob& job,
                        hanabi::lava_gpu::Params& out) {
    const auto inputs = hanabi::background::field_inputs(job.scene, {});
    if (inputs.lava_blobs.empty() ||
        inputs.lava_blobs.size() >
            static_cast<std::size_t>(hanabi::lava_gpu::kMaxBlobs))
        return false;
    out = {};
    out.window[0] = inputs.width;
    out.window[1] = inputs.height;
    out.window[2] = inputs.lava_intensity;
    out.window[3] = inputs.lava_fg_luminance;
    out.background[0] = inputs.background.r;
    out.background[1] = inputs.background.g;
    out.background[2] = inputs.background.b;
    out.background[3] = 1.0f;
    out.counts[0] = static_cast<float>(inputs.lava_blobs.size());
    for (std::size_t i = 0; i < inputs.lava_blobs.size(); ++i) {
        const auto& b = inputs.lava_blobs[i];
        auto& o = out.blobs[i];
        o.cell_pos[0] = b.cell_x;
        o.cell_pos[1] = b.cell_y;
        o.cell_pos[2] = b.x;
        o.cell_pos[3] = b.y;
        o.shape[0] = b.stretch;
        o.shape[1] = b.reach;
        o.shape[2] = b.lamp.r;
        o.shape[3] = b.lamp.g;
        o.lamp[0] = b.lamp.b;
    }
    return true;
}

// One smoke field's uniform block, from the job the CPU field would
// have evaluated. The turn uses smoke.h's own period, in doubles,
// before it narrows to the float the shader moves on.
inline hanabi::lava_gpu::SmokeParams smoke_params(
    const hanabi::background::FieldJob& job) {
    hanabi::lava_gpu::SmokeParams out;
    constexpr double kPeriodS = 1200.0;
    out.window[0] = job.win_w;
    out.window[1] = job.win_h;
    out.window[2] = job.scale;
    out.window[3] = static_cast<float>(
        (job.time - std::floor(job.time / kPeriodS) * kPeriodS) / kPeriodS *
        6.2832);
    const auto put = [](float* dst, theme::Rgb c) {
        dst[0] = static_cast<float>(c.r);
        dst[1] = static_cast<float>(c.g);
        dst[2] = static_cast<float>(c.b);
        dst[3] = 1.0f;
    };
    put(out.canvas, job.palette.canvas);
    put(out.accent, job.palette.accent);
    put(out.foreground, job.palette.foreground);
    put(out.muted, job.palette.muted);
    return out;
}


inline hanabi::lava_gpu::FieldParams field_params(
    const hanabi::background::FieldJob& job) {
    using P = hanabi::background::Preset;
    const auto in = hanabi::background::field_inputs(job.scene, {});
    hanabi::lava_gpu::FieldParams out;
    const int scene = job.preset == P::Northlight ? 0
                    : job.preset == P::DeepCurrent ? 1
                    : job.preset == P::Fogline ? 2
                    : job.preset == P::TidalReef ? 3
                    : job.preset == P::SilkLoom ? 4
                    : job.preset == P::Flock ? 5
                    : job.preset == P::Beach ? 6
                    : job.preset == P::Orbit ? 7 : 8;
    out.window[0] = in.width; out.window[1] = in.height;
    out.window[2] = static_cast<float>(scene); out.window[3] = job.scrim;
    out.clock[0] = in.ph; out.clock[1] = in.time;
    out.clock[2] = in.beach_t; out.clock[3] = in.orbit_t;
    out.input[0] = in.mouse_x; out.input[1] = in.mouse_y;
    out.input[2] = in.mouse_inside ? 1.0f : 0.0f;
    out.input[3] = in.reduced_motion ? 1.0f : 0.0f;
    out.activity[0] = in.scroll; out.activity[1] = in.stream_rate;
    out.activity[2] = in.deep_py[0]; out.activity[3] = in.deep_py[1];
    const auto put = [](float* dst, hanabi::background::Rgba c) {
        dst[0] = c.r; dst[1] = c.g; dst[2] = c.b; dst[3] = 1.0f;
    };
    put(out.base, job.base); put(out.foreground, in.foreground);
    put(out.accent, in.accent); put(out.highlight, in.highlight);
    put(out.success, in.success); put(out.bubble, in.bubble);
    out.beach[0] = in.beach_horizon; out.beach[1] = in.beach_day;
    out.beach[2] = in.beach_dusk; out.beach[3] = in.beach_sun_h;
    out.beach_sun[0] = in.beach_sun_x; out.beach_sun[1] = in.beach_sun_y;
    put(out.beach_zenith, in.beach_zenith);
    put(out.beach_horizon, in.beach_horizon_c);
    for (int i = 0; i < 18; ++i) {
        out.birds[i][0] = in.birds[i].x; out.birds[i][1] = in.birds[i].y;
        out.birds[i][2] = in.birds[i].lift;
    }
    for (int layer = 0; layer < 2; ++layer)
        for (int mx = 0; mx < 8; ++mx)
            for (int my = 0; my < 8; ++my) {
                float* dst = out.deep_offsets[layer * 64 + mx * 8 + my];
                dst[0] = in.deep_offsets[layer][mx][my].x;
                dst[1] = in.deep_offsets[layer][mx][my].y;
            }
    for (int i = 0; i < 3; ++i) {
        out.walkers[i][0] = in.beach_walkers[i].x;
        out.walkers[i][1] = in.beach_walkers[i].y;
    }
    for (int i = 0; i < 5; ++i) {
        out.satellites[i][0] = in.orbit_satellites[i].x;
        out.satellites[i][1] = in.orbit_satellites[i].y;
    }
    return out;
}

inline void render_gpu_entry(FieldEntry& entry, double now, bool moving) {
    if (!entry.gpu_job) return;
    const bool smoke =
        entry.gpu_job->preset == hanabi::background::Preset::Smoke;
    const bool lava =
        entry.gpu_job->preset == hanabi::background::Preset::Lava;
    if (moving &&
        (lava || entry.gpu_dirty ||
         hanabi::backdrop_field_due(now, entry.gpu_job->time))) {
        // The lamp advances on every frame, because a fragment shader
        // at the backing size is still cheap and its rims are the
        // picture. Fields keep the rate the CPU field had:
        // a scroll holding Active shouldn't buy sixty passes a second
        // for steps of a quarter of a texel, on any processor.
        entry.gpu_job->time = now;
        entry.gpu_job->scene.field_uniforms.time = static_cast<float>(now);
        entry.gpu_dirty = true;
    }
    if (!entry.gpu_dirty) return;
    const auto refuse = [&] {
        entry.gpu_job.reset();
        entry.gpu_dirty = false;
        entry.gpu_refused = true;
        entry.requested_time = -1.0;
        if (entry.gpu_live && entry.gpu.image == 0) {
            entry.gpu_live = false;
            entry.tex = TextureType{};
            entry.w = entry.h = 0;
        }
    };
    hanabi::lava_gpu::Params params;
    if (lava && !lava_params(*entry.gpu_job, params)) {
        refuse();
        return;
    }
    // Backing pixels, not points: the display's own scale, times a
    // supersampled capture's. This is the whole point of the pass --
    // the field it replaces had a texel for every six points, which
    // is twelve backing pixels on a Retina panel, and a blob's rim
    // spans ten to twenty points. Linear filtering was on the whole
    // time; two or three samples across a rim just don't make a curve,
    // they make a polygon with soft corners.
    const float scale = entry.gpu_job->scale * hanabi::viewport::scale();
    // The smoke's target is the CPU field's grid instead (lava_gpu.h):
    // the move is about the core, not the picture.
    const auto grid = hanabi::background::field_size(
        entry.gpu_job->preset, entry.gpu_job->win_w, entry.gpu_job->win_h);
    const int w = !lava ? grid.w
                        : std::max(1, static_cast<int>(std::lround(
                                          entry.gpu_job->win_w * scale)));
    const int h = !lava ? grid.h
                        : std::max(1, static_cast<int>(std::lround(
                                          entry.gpu_job->win_h * scale)));
    const hanabi::AutoreleaseFrame pool;
    hanabi::prof::Scope _p("backdrop.gpu_pass");
    const bool made =
        smoke ? hanabi::lava_gpu::render_smoke(entry.gpu, w, h,
                                               smoke_params(*entry.gpu_job))
        : lava ? hanabi::lava_gpu::render(entry.gpu, w, h, params)
               : hanabi::lava_gpu::render_field(
                     entry.gpu, w, h, field_params(*entry.gpu_job));
    if (!made) {
        refuse();
        return;
    }
    if (!entry.gpu_live && entry.tex.img_id != 0) {
        if (entry.retired.img_id != 0) afterhours::unload_texture(entry.retired);
        entry.retired = entry.tex;
    }
    entry.gpu_live = true;
    entry.gpu_dirty = false;
    entry.tex = TextureType{static_cast<float>(w), static_cast<float>(h),
                            entry.gpu.image, entry.gpu.texture_view,
                            entry.gpu.sampler};
    entry.w = w;
    entry.h = h;
    hanabi::prof::tick("backdrop.gpu_rendered");
    hanabi::prof::tick("smoke.installed");
}

// The lamp, before the frame. Entries drawn last frame are the ones
// worth a pass; a palette with no entry yet gets the CPU field in
// field_entry and joins the shader a frame later. A live resize
// keeps stretching the target it has, for the reason field_entry gives: the size settles, then one pass makes
// the new one.
inline void render_gpu_fields() {
#if defined(AFTER_HOURS_USE_METAL)
    // A lava palette's target is the window's backing size -- about
    // 29 MB on a Retina laptop, one a palette, twelve allowed -- and
    // nothing used to let one go while its entry stood. Cycling themes
    // or turning the backdrop off kept every lamp the window had ever
    // shown. The small texel grids stay, because remaking one costs a
    // synchronous CPU field and holding one costs a few hundred
    // kilobytes; a large target nobody has drawn for ten seconds goes,
    // and its palette takes the CPU field for one frame if it comes
    // back, exactly as a palette appearing out of nowhere does.
    {
        const double now = hanabi::ui_clock::now_seconds();
        for (FieldEntry& entry : field_cache().entries) {
            if (!entry.gpu_live || entry.last_seen <= 0.0 ||
                now - entry.last_seen < 10.0 ||
                static_cast<long long>(entry.w) * entry.h < 1000000)
                continue;
            const hanabi::AutoreleaseFrame pool;
            hanabi::lava_gpu::destroy(entry.gpu);
            entry.gpu_live = false;
            entry.gpu_dirty = false;
            entry.gpu_job.reset();
            entry.tex = TextureType{};
            entry.w = entry.h = 0;
        }
    }
    if (!((preset() == hanabi::background::Preset::Lava &&
           hanabi::lava_gpu::enabled()) ||
          (preset() == hanabi::background::Preset::Smoke &&
           hanabi::lava_gpu::smoke_enabled()) ||
          (shader_field(preset()) && hanabi::lava_gpu::field_enabled())))
        return;
    FieldCache& cache = field_cache();
    const std::uint32_t frame =
        afterhours::graphics::metal_detail::g_frame_index;
    const double now = hanabi::ui_clock::now_seconds();
    const bool headless = hanabi::ui_clock::headless_run();
    if (!headless && cache.last_win_w > 0.0f &&
        now - cache.size_changed_at < 0.15)
        return;
    const bool moving = hanabi::backdrop_moving();
    for (FieldEntry& entry : cache.entries) {
        if (entry.frame_decided && entry.frame != frame) continue;
        render_gpu_entry(entry, now, moving);
    }
#endif
}


}  // namespace detail

inline void render_gpu_fields() { detail::render_gpu_fields(); }

// What the lamp's pass has done, for the scripted gate.
inline hanabi::lava_gpu::Stats lava_gpu_stats() {
    return hanabi::lava_gpu::stats();
}

// The backdrop inside `rect`, in one surface's palette and sampled in
// window coordinates, so the geometry never restarts where a pane
// begins. A photo is one picture for the window: each surface repaints
// its own slice of it, which is what lets the bed wear the veil without
// the panes wearing it too.
inline void draw_field(RectangleType rect, const FieldPalette& palette) {
    const float winW = hanabi::viewport::width();
    const float winH = hanabi::viewport::height();
    const theme::Color canvas = theme::color::to_color(palette.canvas);
    if (!backdrop_on()) {
        afterhours::draw_rectangle(rect, canvas);
        return;
    }
    if (preset() == hanabi::background::Preset::Photo) {
        const auto u = background_pane::uniforms(
            LayoutComponent::Rect{0.0f, 0.0f, winW, winH}, -1.0f, -1.0f,
            true, hanabi::ui_clock::reduce_motion(), 0, false, 0.0f,
            0.0f, thread_id(), 0.0f);
        background_pane::draw(
            RectangleType{0.0f, 0.0f, winW, winH},
            hanabi::background::scene_for(preset(), u), canvas,
            hanabi::background::scrim_alpha(
                hanabi::background::dim_from_key(
                    Settings::get().get_background_dim())),
            &rect);
        return;
    }
    if (detail::FieldEntry* entry = detail::field_entry(winW, winH, palette)) {
        const RectangleType src{rect.x / winW * entry->w,
                                rect.y / winH * entry->h,
                                rect.width / winW * entry->w,
                                rect.height / winH * entry->h};
        afterhours::draw_texture_pro(entry->tex, src, rect,
                                     Vector2Type{0.0f, 0.0f}, 0.0f,
                                     theme::Color{255, 255, 255, 255});
        return;
    }
    afterhours::draw_rectangle(rect, canvas);
}

inline theme::Color veil_color() {
    theme::Color c = theme::chrome::bed();
    c.a = static_cast<unsigned char>(std::lround(0.30 * 255.0));
    return c;
}

// Frame and gutters: the chrome field under the bed at 30%, for every
// backdrop. The veil is the bed's alone -- a pane body, the sidebar's
// own field and Settings all show the field plain, and putting the veil
// everywhere the smoke drew was what flattened them. Flat with no
// backdrop.
inline void draw_bed(RectangleType rect) {
    if (!backdrop_on()) {
        afterhours::draw_rectangle(rect, theme::chrome::bed());
        return;
    }
    draw_field(rect, chrome_palette());
    afterhours::draw_rectangle(rect, veil_color());
}

inline void draw_rounded(RectangleType r, float radius, theme::Color c) {
    if (r.width <= 0.0f || r.height <= 0.0f) return;
    const float roundness =
        std::clamp(radius / (std::min(r.width, r.height) * 0.5f), 0.0f, 1.0f);
    afterhours::draw_rectangle_rounded(r, roundness, 8, c, std::bitset<4>().set());
}

// Black 32%, blur 11, y 4 for a window card; 45%/11/5 for a mini window.
// Afterhours has no Gaussian, so the blur is a stack of growing rounded
// rectangles whose alphas sum to the token -- tuned once against a capture,
// the way the token file says to.
inline void draw_shadow(RectangleType r, float radius, theme::ShadowToken s) {
    if (s.alpha <= 0.0) return;
    // Enough steps that the falloff doesn't band into a black outline,
    // with the alpha following a Gaussian rather than a line: most of
    // the weight sits under the card, where nobody sees the steps.
    constexpr int kSteps = 18;
    double weight = 0.0;
    for (int i = 1; i <= kSteps; ++i) {
        const double t = static_cast<double>(i) / kSteps;
        weight += std::exp(-2.2 * t * t);
    }
    for (int i = kSteps; i >= 1; --i) {
        const float grow = s.radius * static_cast<float>(i) / kSteps;
        const double t = static_cast<double>(i) / kSteps;
        theme::Color c{0, 0, 0, 0};
        c.a = static_cast<unsigned char>(std::lround(
            s.alpha * 255.0 * std::exp(-2.2 * t * t) / weight));
        draw_rounded(RectangleType{r.x - grow, r.y - grow + s.y,
                                   r.width + 2 * grow, r.height + 2 * grow},
                     radius + grow, c);
    }
}

// Cut one card's corners back to the bed. `corners` bits follow the
// drawing order top-left, top-right, bottom-right, bottom-left.
inline void cut_corners(RectangleType r, float radius, int corners = 0xf,
                        const theme::Color* ground = nullptr) {
    if (radius <= 0.0f || r.width <= 0.0f || r.height <= 0.0f) return;
    const int rad = static_cast<int>(std::ceil(radius));
    for (int corner = 0; corner < 4; ++corner) {
        if ((corners & (1 << corner)) == 0) continue;
        const bool right = corner == 1 || corner == 2;
        const bool bottom = corner >= 2;
        const float cx = right ? r.x + r.width - radius : r.x + radius;
        const float cy = bottom ? r.y + r.height - radius : r.y + radius;
        for (int row = 0; row < rad; ++row) {
            // The row's distance from the corner centre, and how far the
            // curve stands in from the card's edge there.
            const float dy = radius - (static_cast<float>(row) + 0.5f);
            const float inside =
                radius - std::sqrt(std::max(0.0f, radius * radius - dy * dy));
            if (inside <= 0.05f) continue;
            const float y = bottom ? r.y + r.height - 1.0f - row : r.y + row;
            const float x = right ? r.x + r.width - inside : r.x;
            (void)cx;
            (void)cy;
            if (ground != nullptr)
                afterhours::draw_rectangle(RectangleType{x, y, inside, 1.0f}, *ground);
            else
                draw_bed(RectangleType{x, y, inside, 1.0f});
        }
    }
}

// The centred grab capsule in a gutter: 5x46, text at 22%, 40% dragging.
inline void draw_grab(RectangleType gutter, bool row, bool dragging) {
    theme::Color ink = theme::text_primary();
    ink.a = static_cast<unsigned char>(
        std::lround((dragging ? theme::opacity::kGrabBarDragging
                              : theme::opacity::kGrabBar) *
                    255.0));
    const float w = row ? theme::geometry::split::kGrabWidth
                        : std::min(theme::geometry::split::kGrabHeight, gutter.width);
    const float h = row ? std::min(theme::geometry::split::kGrabHeight, gutter.height)
                        : theme::geometry::split::kGrabWidth;
    draw_rounded(RectangleType{gutter.x + (gutter.width - w) * 0.5f,
                               gutter.y + (gutter.height - h) * 0.5f, w, h},
                 theme::geometry::split::kGrabWidth * 0.5f, ink);
}

// One device pixel in drawn coordinates. A windowed run rasterises logical
// points at the display's DPI and a headless one at its render scale, and
// neither number is the other's: dpi_scale() answers 1 offscreen on purpose.
inline float device_pixel() {
    const float scale = std::max(
        {1.0f, afterhours::graphics::metal_detail::dpi_scale(),
         static_cast<float>(afterhours::graphics::render_scale())});
    return 1.0f / scale;
}

// Where a selected tab meets its pane, noted by the tab strip for the ring
// below it.
//
// The ring is built by the main pane and the tab by the strip, and the strip
// is the only one of the two that knows where the selected tab landed after
// scrolling, clipping and a drag. Draw closures run after every system has
// built its frame, so the strip leaves the interval here and the ring's
// closure reads it on the way to the screen. The seam travels with the
// interval because one pane id can carry an outer stage tab and a mini strip
// in the same frame, and only the tab standing on this body's top edge may
// open this body's ring. The main pane clears the list before it builds the
// shell, so a frame that draws no strip can't inherit last frame's join.
struct TabJoin {
    int pane = -1;
    float seam = 0.0f, left = 0.0f, right = 0.0f;
};
inline std::vector<TabJoin>& tab_joins() {
    static std::vector<TabJoin> joins;
    return joins;
}
inline void clear_tab_joins() { tab_joins().clear(); }
inline void note_tab_join(TabJoin join) { tab_joins().push_back(join); }
inline std::optional<TabJoin> tab_join_for(int pane, float seam) {
    for (const TabJoin& join : tab_joins())
        if (join.pane == pane && std::abs(join.seam - seam) < 0.5f)
            return join;
    return std::nullopt;
}

// One outline on the focused panel, in its own stripe, at the silhouette's
// radius. Drawn as four edges and four arcs' worth of short strokes,
// because a rounded-lines primitive takes a roundness fraction this
// renderer quantises badly at 13 on a tall card.
//
// Strength is the caller's to pass, and only the pane ring passes the
// reader's. A tab drop preview and a file-drag highlight borrow this
// painter to say where something would land, so they keep the token's
// strength whatever the focus ring is set to. The ink travels the same way:
// the pane ring resolves its own pane's stripe while that pane's scope is
// up, because a draw closure runs long after the scope ended and whatever
// it read from theme:: then would be the chrome palette.
//
// `opening` is the selected tab standing on the top edge, foot tip to foot
// tip. The top run stops at each tip instead of cutting across the join,
// and it stops cleanly there rather than nearly there: a concave foot's
// tangent at its tip is horizontal (tab_shape.h), so the ring arriving
// along the seam and the foot leaving along it are one curve. Painting the
// tab's fill back over a finished ring would look the same in a still and
// break the moment the header under it wasn't the tab's colour, which it
// often isn't -- tab, header and transcript are three readable steps.
inline void draw_focus_ring(
    RectangleType r, float radius,
    double strength = theme::stroke::kPaneFocusStrengthDefault,
    std::optional<TabJoin> opening = std::nullopt,
    std::optional<theme::Color> stripe = std::nullopt) {
    const float width = theme::stroke::pane_focus_width(strength);
    // The pane stripe, not the authored accent slot.
    theme::Color ink =
        stripe.value_or(theme::color::to_color(theme::roles().stripe));
    ink.a = static_cast<unsigned char>(
        std::lround(theme::stroke::pane_focus_opacity(strength) * 255.0));
    const float inset = width * 0.5f;
    const RectangleType q{r.x + inset, r.y + inset, r.width - width,
                          r.height - width};
    if (opening) {
        opening->left = std::clamp(opening->left, r.x, r.x + r.width);
        opening->right = std::clamp(opening->right, r.x, r.x + r.width);
        if (opening->right <= opening->left) opening.reset();
    }
    // Straight runs. The top one is whatever the tab isn't standing on.
    const auto run = [&](float a, float b, float y) {
        if (b > a)
            afterhours::draw_rectangle(RectangleType{a, y, b - a, width}, ink);
    };
    if (opening) {
        run(q.x + radius, std::min(opening->left, q.x + q.width - radius), r.y);
        run(std::max(opening->right, q.x + radius), q.x + q.width - radius, r.y);
    } else {
        run(q.x + radius, q.x + q.width - radius, r.y);
    }
    run(q.x + radius, q.x + q.width - radius, r.y + r.height - width);
    // A tab that reaches a side takes that top corner with it, and the side
    // run then goes all the way to the seam: the straight seam a flush tab
    // continues, rather than a rounded cut under a tab that shed its notch.
    const bool left_straight = opening && opening->left <= r.x + inset;
    const bool right_straight =
        opening && opening->right >= r.x + r.width - inset;
    const auto side = [&](float x, bool straight) {
        const float top = straight ? r.y : q.y + radius;
        const float bottom = q.y + q.height - radius;
        if (bottom > top)
            afterhours::draw_rectangle(
                RectangleType{x, top, width, bottom - top}, ink);
    };
    side(r.x, left_straight);
    side(r.x + r.width - width, right_straight);
    // Corners, a point every few degrees at the ring's own width. Enough of
    // them that the arc reads as a curve at retina scale instead of a row of
    // beads, and a top corner only keeps the part the tab isn't covering.
    constexpr int kSteps = 24;
    for (int corner = 0; corner < 4; ++corner) {
        const bool right = corner == 1 || corner == 2;
        const bool bottom = corner >= 2;
        if (!bottom && (right ? right_straight : left_straight)) continue;
        const float cx = right ? r.x + r.width - radius : r.x + radius;
        const float cy = bottom ? r.y + r.height - radius : r.y + radius;
        for (int i = 0; i <= kSteps; ++i) {
            const double a =
                (static_cast<double>(i) / kSteps) * 1.5707963;
            const float dx = static_cast<float>(std::cos(a)) * (radius - inset);
            const float dy = static_cast<float>(std::sin(a)) * (radius - inset);
            const float x = cx + (right ? dx : -dx);
            const float y = cy + (bottom ? dy : -dy);
            if (!bottom && opening &&
                (right ? x < opening->right : x > opening->left))
                continue;
            afterhours::draw_circle_v(afterhours::vec2{x, y}, width * 0.5f, ink);
        }
    }
}

// The traffic lights a headless capture can't get from the window server.
// A real window draws its own, moved as one run to x 14 with the centre
// 24 from the top (sokol_impl.mm); this is only for the offscreen path,
// at the platform's measured 14pt diameter and 23pt pitch.
inline void draw_traffic_lights() {
    const theme::Color fills[3] = {{255, 95, 87, 255},
                                   {254, 188, 46, 255},
                                   {40, 200, 64, 255}};
    const float d = theme::geometry::window::kTrafficLightDiameterHanabi;
    for (int i = 0; i < 3; ++i) {
        const float cx = theme::geometry::window::kTrafficLightCloseX + d * 0.5f +
                         theme::geometry::window::kTrafficLightPitchHanabi *
                             static_cast<float>(i);
        afterhours::draw_circle_v(
            afterhours::vec2{cx, theme::geometry::window::kTrafficLightCenterY},
            d * 0.5f, fills[i]);
        theme::Color edge{0, 0, 0, 36};
        afterhours::draw_circle_lines(static_cast<int>(cx),
                                      static_cast<int>(theme::geometry::window::
                                                           kTrafficLightCenterY),
                                      d * 0.5f, edge);
    }
}

}  // namespace ecs::shell
