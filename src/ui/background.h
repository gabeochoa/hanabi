#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::background {

enum class Preset : int {
    Off = 0, Gradient, Glow, Aurora, Lava, Embers, Solid, Photo, Smoke,
    Flock, Beach, Orbit, Northlight, DeepCurrent, Fogline, TidalReef,
    SilkLoom, TestCard
};

struct Entry {
    Preset preset;
    const char* key;
    const char* label;
};

inline constexpr Entry kPresets[] = {
    {Preset::Smoke, "smoke", "Lights in smoke"},
    {Preset::Off, "off", "Off"},
    {Preset::Gradient, "gradient", "Moving Gradient"},
    {Preset::Glow, "glow", "Mouse Glow"},
    {Preset::Aurora, "aurora", "Aurora Veil"},
    {Preset::Lava, "lava", "Lava Lamp"},
    {Preset::Embers, "embers", "Ember Motes"},
    {Preset::Flock, "flock", "Flock"},
    {Preset::Beach, "beach", "Beach day"},
    {Preset::Orbit, "orbit", "Earth Orbit"},
    {Preset::Northlight, "northlight", "Northlight"},
    {Preset::DeepCurrent, "deep-current", "Deep current"},
    {Preset::Fogline, "fogline", "Fogline"},
    {Preset::TidalReef, "tidal-reef", "Tidal Reef"},
    {Preset::SilkLoom, "silk-loom", "Silk Loom"},
    {Preset::TestCard, "test-card", "Diagnostic test card"},
    {Preset::Solid, "solid", "Solid Colour"},
    {Preset::Photo, "photo", "Photo"},
};
inline constexpr std::size_t kPresetCount = sizeof(kPresets) / sizeof(kPresets[0]);

inline Preset preset_from_key(std::string_view key) {
    for (const Entry& e : kPresets)
        if (key == e.key) return e.preset;
    // A key this build doesn't know gets the default look, not a flat
    // window nobody asked for.
    return Preset::Smoke;
}
inline const char* key_of(Preset p) {
    for (const Entry& e : kPresets)
        if (e.preset == p) return e.key;
    return "off";
}
inline const char* label_of(Preset p) {
    for (const Entry& e : kPresets)
        if (e.preset == p) return e.label;
    return "Off";
}

enum class Dim : int { Subtle = 0, Balanced, Vivid };
inline constexpr const char* kDimKeys[] = {"subtle", "balanced", "vivid"};
inline constexpr const char* kDimLabels[] = {"Subtle", "Balanced", "Vivid"};
inline Dim dim_from_key(std::string_view key) {
    for (int i = 0; i < 3; ++i)
        if (key == kDimKeys[i]) return static_cast<Dim>(i);
    return Dim::Balanced;
}
inline const char* key_of(Dim d) { return kDimKeys[static_cast<int>(d)]; }
inline float scrim_alpha(Dim d) {
    switch (d) {
        case Dim::Subtle: return 0.62f;
        case Dim::Vivid: return 0.12f;
        case Dim::Balanced: break;
    }
    return 0.32f;
}

// How much of a lava pixel the lamp keeps. Balanced is the reference's
// own 0.40, with the pane's ground keeping the rest and the composited
// pixel capped for body text; the other two strengths are this client's
// setting moving that one share, rather than a scrim over a finished
// lamp. A scrim was how lava went wrong before: six additive blobs under
// a 32% canvas wash is neither the share nor the cap.
inline float lava_intensity(Dim d) {
    switch (d) {
        case Dim::Subtle: return 0.25f;
        case Dim::Vivid: return 0.55f;
        case Dim::Balanced: break;
    }
    return 0.40f;
}

struct Rgba {
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
};

// Whether a preset moves on its own. A solid colour and a photo are still
// by definition, and Off draws nothing; everything else is a field on a
// clock, the diagnostic test card included.
inline bool animated(Preset p) {
    return p != Preset::Off && p != Preset::Solid && p != Preset::Photo;
}

// How many window points one field texel covers, per scene. The field is
// bilinear-upscaled by the GPU, so this is a question about the smallest
// thing a scene draws, not about the window: lava's blobs are hundreds of
// points across, though their rims aren't, so the lamp takes 6 like the
// smoke; a gradient still changes nothing a person can see at 12,
// while the flock's birds, the beach's palm, orbit's stars and the deep
// current's dots are a few points wide and turn into smudges past the
// 3-point texel they always had. Smoke sits between -- its tendrils are
// tens of points, and 6 keeps them while quartering the work. Captures of
// every scene at 3/6/8/12 are what picked these (docs/perf/BACKDROP.md).
inline float texel_points(Preset p) {
    switch (p) {
        case Preset::Gradient:
        case Preset::Glow:
        case Preset::Aurora: return 12.0f;
        case Preset::TidalReef:
        case Preset::SilkLoom: return 8.0f;
        case Preset::Lava:
        case Preset::Smoke:
        case Preset::Northlight:
        case Preset::Fogline: return 6.0f;
        default: return 3.0f;  // embers, flock, beach, orbit, deep, test card, stills
    }
}

struct FieldSize { int w = 8, h = 8; };
inline FieldSize field_size(Preset p, float winW, float winH) {
    const float texel = texel_points(p);
    return {std::max(8, static_cast<int>(winW / texel)),
            std::max(8, static_cast<int>(winH / texel))};
}

// The pure half of "should the backdrop be moving right now", so the
// frame policy and the shell can't disagree about it. A headless run's
// clock is pinned, so nothing is due there however animated the scene is;
// reduced motion, a hidden window and an inactive app all hold the field
// still, which is what the uniform block's focus clock always meant. A
// reader who hasn't touched anything in a while holds it still too
// (backdrop_activity.h picks the threshold): the field freezes where it
// stands, the window falls back to the idle pulse, and the next input
// anywhere starts it again.
inline bool backdrop_animating(Preset p, bool reduced_motion, bool visible,
                               bool active, bool headless, bool reader_idle) {
    return animated(p) && !reduced_motion && visible && active && !headless &&
           !reader_idle;
}

// The solid-colour store (iss-xxxx, the reference's b405506ecc9d: a background
// is a photo or a solid colour, kept in one store beside the animated
// presets). Colours are named, not free hex, so the Settings swatches and the
// persisted value can never disagree about what a key means.
struct ColourEntry {
    const char* key;
    const char* label;
    const char* hex;  // #RRGGBB
};
inline constexpr ColourEntry kColours[] = {
    {"midnight", "Midnight", "#16233F"}, {"forest", "Forest", "#1E3D2F"},
    {"plum", "Plum", "#3A2340"},         {"ember", "Ember", "#4A2A1A"},
    {"slate", "Slate", "#2E3440"},       {"paper", "Paper", "#E8E2D6"},
};
inline constexpr std::size_t kColourCount = sizeof(kColours) / sizeof(kColours[0]);

inline Rgba rgba_from_hex(std::string_view hex, Rgba fallback) {
    if (!hex.empty() && hex.front() == '#') hex.remove_prefix(1);
    if (hex.size() != 6) return fallback;
    const auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    const auto byte = [&](std::size_t i) -> float {
        const int hi = nib(hex[i]), lo = nib(hex[i + 1]);
        return (hi < 0 || lo < 0) ? -1.0f : static_cast<float>(hi * 16 + lo) / 255.0f;
    };
    const float r = byte(0), g = byte(2), b = byte(4);
    if (r < 0.0f || g < 0.0f || b < 0.0f) return fallback;
    return {r, g, b, 1.0f};
}
inline const ColourEntry& colour_from_key(std::string_view key) {
    for (const ColourEntry& e : kColours)
        if (key == e.key) return e;
    return kColours[0];
}
inline Rgba solid_rgba(std::string_view colourKey) {
    return rgba_from_hex(colour_from_key(colourKey).hex, {0.09f, 0.14f, 0.25f, 1.0f});
}

}  // namespace hanabi::background
#include "background_fields.h"
namespace hanabi::background {

struct Uniforms {
    float resolution[2] = {1.0f, 1.0f};
    float time = 0.0f;
    float time_delta = 0.0f;
    int frame = 0;
    float mouse[2] = {0.0f, 0.0f};  // in pane coordinates
    bool mouse_inside = false;
    float scroll = 0.0f;            // transcript scroll offset, pixels
    float pane_origin[2] = {0.0f, 0.0f};
    bool focus = true;
    float time_focus = 0.0f;
    bool reduced_motion = false;
    int status = 0;                 // 0 idle, 1 running, 2 waiting on you
    float time_status = 0.0f;
    float stream_rate = 0.0f;       // rows per second landing live
    float run_elapsed = 0.0f;
    bool tool_active = false;
    Rgba background;
    Rgba foreground;
    Rgba accent;
    Rgba highlight, attention, success, bubble;
    float lava_intensity_value = 0.40f;
    bool light = false;
    std::uint32_t thread_hash = 0;
    float glow = 0.0f;              // 0..1, the pane's attention pulse
    Rgba solid{0.09f, 0.14f, 0.25f, 1.0f};  // Preset::Solid's colour
    std::string photo;                      // Preset::Photo's file ("" = none)
};

struct Quad {
    float x = 0, y = 0, w = 0, h = 0;
    Rgba tl, bl, tr, br;
};
struct Blob {
    float x = 0, y = 0, r = 0;
    Rgba inner, outer;
};
struct Scene {
    std::vector<Quad> quads;
    std::vector<Blob> blobs;
    bool additive = false;
    std::string photo;  // Preset::Photo: drawn (fitted, centred) under the scrim
    // A per-pixel field (background_fields.h), with the uniforms it was
    // built from. Off means the scene is primitives alone.
    Preset field = Preset::Off;
    Uniforms field_uniforms;
    [[nodiscard]] bool empty() const {
        return quads.empty() && blobs.empty() && photo.empty() && field == Preset::Off;
    }
};

inline std::uint32_t hash_id(std::string_view id) {
    std::uint32_t h = 2166136261u;
    for (unsigned char c : id) {
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

namespace detail {
constexpr float kTau = 6.28318530718f;
inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline Rgba mix(Rgba a, Rgba b, float t) {
    t = clamp01(t);
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t,
            a.a + (b.a - a.a) * t};
}
inline Rgba with_alpha(Rgba c, float a) { return {c.r, c.g, c.b, clamp01(a)}; }
inline float lane(std::uint32_t hash, int k) {
    std::uint32_t v = hash ^ (static_cast<std::uint32_t>(k) * 0x9E3779B9u);
    v ^= v >> 15;
    v *= 0x2C1B3C6Du;
    v ^= v >> 12;
    return static_cast<float>(v & 0xFFFFu) / 65536.0f;
}
inline float clock(const Uniforms& u) {
    if (u.reduced_motion) return 0.0f;
    if (!u.focus) return u.time_focus;
    return u.time;
}
inline Rgba warm(const Uniforms& u) {
    const Rgba amber{1.0f, 0.62f, 0.25f, 1.0f};
    return mix(u.accent, amber, u.light ? 0.25f : 0.45f);
}
inline Rgba cool(const Uniforms& u) {
    const Rgba teal{0.25f, 0.75f, 0.85f, 1.0f};
    return mix(u.accent, teal, 0.5f);
}
}  // namespace detail

inline void gradient(const Uniforms& u, Scene& out) {
    using namespace detail;
    const float t = clock(u) * 0.06f + lane(u.thread_hash, 1);
    const float w = u.resolution[0], h = u.resolution[1];
    const int bands = 3;
    const float bw = w / static_cast<float>(bands);
    const float strength = u.light ? 0.28f : 0.38f;
    const auto top = [&](int i) {
        const float ph = t * kTau + static_cast<float>(i) * 2.1f;
        return with_alpha(mix(u.accent, cool(u), 0.5f + 0.5f * std::sin(ph)), strength);
    };
    const auto bottom = [&](int i) {
        const float ph = t * kTau + static_cast<float>(i) * 2.1f;
        return with_alpha(mix(u.accent, warm(u), 0.5f + 0.5f * std::cos(ph * 0.7f)),
                          strength * 0.8f);
    };
    for (int i = 0; i < bands; ++i)
        out.quads.push_back(Quad{static_cast<float>(i) * bw, 0.0f, bw + 1.0f, h, top(i), bottom(i),
                                 top(i + 1), bottom(i + 1)});
}

inline void glow(const Uniforms& u, Scene& out) {
    using namespace detail;
    const float w = u.resolution[0], h = u.resolution[1];
    const float cx = u.mouse_inside ? u.mouse[0] : w * 0.5f;
    const float cy = u.mouse_inside ? u.mouse[1] : h * 0.42f;
    const float base = std::min(w, h) * 0.48f + u.glow * 60.0f;
    const float pulse = u.status == 1 ? 1.0f + 0.06f * std::sin(clock(u) * 2.2f) : 1.0f;
    const float alpha = (u.light ? 0.22f : 0.34f) + u.glow * 0.15f;
    out.blobs.push_back(Blob{cx, cy, base * pulse, with_alpha(u.accent, alpha),
                             with_alpha(u.accent, 0.0f)});
    out.blobs.push_back(Blob{cx, cy, base * 0.45f * pulse, with_alpha(warm(u), alpha * 0.5f),
                             with_alpha(warm(u), 0.0f)});
    out.additive = !u.light;
}

inline void aurora(const Uniforms& u, Scene& out) {
    using namespace detail;
    const float w = u.resolution[0], h = u.resolution[1];
    const float t = clock(u);
    const float r = std::max(w, h) * 0.42f;
    for (int k = 0; k < 5; ++k) {
        const float p = lane(u.thread_hash, 10 + k) * kTau;
        const float x = w * (0.1f + 0.8f * static_cast<float>(k) / 4.0f) +
                        std::sin(t * 0.11f + p) * w * 0.09f;
        const float y = h * 0.30f + std::cos(t * 0.07f + p * 1.3f) * h * 0.14f;
        const Rgba c = (k % 2 == 0) ? cool(u) : mix(u.accent, u.foreground, 0.25f);
        const float a = (u.light ? 0.09f : 0.13f) + 0.03f * std::sin(t * 0.23f + p);
        out.blobs.push_back(Blob{x, y, r, with_alpha(c, a), with_alpha(c, 0.0f)});
    }
    out.additive = !u.light;
}


inline void embers(const Uniforms& u, Scene& out) {
    using namespace detail;
    const float w = u.resolution[0], h = u.resolution[1];
    const float t = clock(u);
    const float speed = 18.0f + std::min(u.stream_rate, 6.0f) * 6.0f;
    const Rgba ember = warm(u);
    for (int k = 0; k < 24; ++k) {
        const float px = lane(u.thread_hash, 40 + k);
        const float py = lane(u.thread_hash, 70 + k);
        const float ps = 0.6f + 0.8f * lane(u.thread_hash, 100 + k);
        const float travel = h + 40.0f;
        const float yy = std::fmod(py * travel + t * speed * ps, travel);
        const float y = h + 20.0f - yy;
        const float x = px * w + std::sin(t * 0.6f + px * kTau) * 14.0f;
        const float life = 1.0f - yy / travel;  // 1 at the foot, 0 at the top
        const float a = (u.light ? 0.30f : 0.45f) * life * (u.tool_active ? 1.3f : 1.0f);
        out.blobs.push_back(Blob{x, y, 6.0f + 8.0f * ps, with_alpha(ember, a), with_alpha(ember, 0.0f)});
    }
    out.additive = !u.light;
}


inline Scene scene_for(Preset p, const Uniforms& u) {
    Scene out;
    if (u.resolution[0] <= 0.0f || u.resolution[1] <= 0.0f) return out;
    switch (p) {
        case Preset::Off: break;
        case Preset::Gradient: gradient(u, out); break;
        case Preset::Glow: glow(u, out); break;
        case Preset::Aurora: aurora(u, out); break;
        case Preset::Embers: embers(u, out); break;
        case Preset::Solid:
            out.quads.push_back(Quad{0.0f, 0.0f, u.resolution[0], u.resolution[1], u.solid,
                                     u.solid, u.solid, u.solid});
            break;
        case Preset::Photo: out.photo = u.photo; break;
        case Preset::Smoke: break;  // the shell draws it (shell_chrome.h)
        case Preset::Lava:
        case Preset::Flock:
        case Preset::Beach:
        case Preset::Orbit:
        case Preset::Northlight:
        case Preset::DeepCurrent:
        case Preset::Fogline:
        case Preset::TidalReef:
        case Preset::SilkLoom:
        case Preset::TestCard:
            out.field = p;
            out.field_uniforms = u;
            break;
    }
    return out;
}

inline std::size_t primitive_count(const Scene& s) {
    return s.quads.size() + s.blobs.size() + (s.field == Preset::Off ? 0 : 1);
}

// One scene pixel, evaluated on the CPU. The shell caches these into the
// same window-sized texture the smoke uses, so a preset runs unbroken
// through the frame, the gutters and the pane bodies and the cards stand
// on it. Drawn as immediate primitives instead, the blobs didn't keep
// the UI's render layers: lava painted giant dark eclipses over panes
// that were already built, and a pane body had to paint solid canvas
// because the scene only existed at window size.
//
// The field inputs for a whole render, prepared for the columns it will
// sample. An empty column list is right for a scene with no field.
inline fields::Inputs field_inputs(const Scene& scene,
                                   const std::vector<float>& xs) {
    fields::Inputs in;
    if (scene.field == Preset::Off) return in;
    const Uniforms& u = scene.field_uniforms;
    in.width = u.resolution[0];
    in.height = u.resolution[1];
    in.time = detail::clock(u);
    in.mouse_x = u.mouse[0];
    in.mouse_y = u.mouse[1];
    in.mouse_inside = u.mouse_inside;
    in.scroll = u.scroll;
    in.stream_rate = u.stream_rate;
    in.reduced_motion = u.reduced_motion;
    in.light = u.light;
    in.background = u.background;
    in.foreground = u.foreground;
    in.accent = u.accent;
    in.highlight = u.highlight;
    in.attention = u.attention;
    in.lava_intensity = u.lava_intensity_value;
    in.success = u.success;
    in.bubble = u.bubble;
    fields::prepare(scene.field, in, xs);
    return in;
}

inline Rgba sample_scene(const Scene& scene, const fields::Inputs& in,
                         float x, float y, int column, Rgba base,
                         float scrim_alpha) {
    Rgba c = base;
    c.a = 1.0f;
    const auto blend = [&](Rgba src) {
        const float a = detail::clamp01(src.a);
        if (scene.additive) {
            c.r = detail::clamp01(c.r + src.r * a);
            c.g = detail::clamp01(c.g + src.g * a);
            c.b = detail::clamp01(c.b + src.b * a);
        } else {
            c.r += (src.r - c.r) * a;
            c.g += (src.g - c.g) * a;
            c.b += (src.b - c.b) * a;
        }
    };
    for (const Quad& q : scene.quads) {
        if (x < q.x || y < q.y || x > q.x + q.w || y > q.y + q.h) continue;
        const float u = q.w > 0.0f ? (x - q.x) / q.w : 0.0f;
        const float v = q.h > 0.0f ? (y - q.y) / q.h : 0.0f;
        blend(detail::mix(detail::mix(q.tl, q.tr, u), detail::mix(q.bl, q.br, u), v));
    }
    for (const Blob& b : scene.blobs) {
        const float dx = x - b.x, dy = y - b.y;
        if (b.r <= 0.0f || dx * dx + dy * dy >= b.r * b.r) continue;
        const float d = std::sqrt(dx * dx + dy * dy);
        // A smooth falloff, not the gradient primitive's hard rim.
        const float t = 1.0f - d / b.r;
        Rgba src = detail::mix(b.outer, b.inner, t);
        src.a = b.inner.a * t * t * (3.0f - 2.0f * t);
        blend(src);
    }
    if (scene.field != Preset::Off) {
        // Palette scenes lay ink over the canvas; the pictured ones
        // replace most of it, and the test card replaces all of it
        // because announcing opaque surfaces is its whole job.
        const auto over = [&](Rgba ink) {
            c.r = detail::clamp01(c.r + ink.r);
            c.g = detail::clamp01(c.g + ink.g);
            c.b = detail::clamp01(c.b + ink.b);
        };
        switch (scene.field) {
            case Preset::Northlight: over(fields::northlight(in, x, y, column)); break;
            case Preset::DeepCurrent: over(fields::deep_current(in, x, y, column)); break;
            case Preset::Fogline: over(fields::fogline(in, x, y, column)); break;
            case Preset::TidalReef: over(fields::tidal(in, x, y, column)); break;
            case Preset::SilkLoom: over(fields::silk(in, x, y, column)); break;
            case Preset::Flock: c = fields::flock(in, x, y, column, base); break;
            case Preset::Beach: c = fields::mix(base, fields::beach(in, x, y, column), 0.88f); break;
            case Preset::Orbit: c = fields::orbit(in, x, y, column, base); break;
            case Preset::TestCard: return fields::test_card(in, x, y, column);
            // The lamp's share and contrast cap are its whole legibility
            // rule, so the scrim below never touches it.
            case Preset::Lava: return fields::lava(in, x, y);
            default: break;
        }
    }
    const float a = detail::clamp01(scrim_alpha);
    c.r += (base.r - c.r) * a;
    c.g += (base.g - c.g) * a;
    c.b += (base.b - c.b) * a;
    c.a = 1.0f;
    return c;
}

// One pixel on its own, preparing its one column. The renderer prepares
// a whole field at once; this is for callers that really do want a pixel.
inline Rgba sample_scene(const Scene& scene, float x, float y, Rgba base,
                         float scrim_alpha) {
    return sample_scene(scene, field_inputs(scene, {x}), x, y, 0, base,
                        scrim_alpha);
}

}  // namespace hanabi::background
