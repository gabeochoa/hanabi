#pragma once

// The CPU form of the backdrop fields: fallback, budget control, and
// the arithmetic the fragment shader in sokol_impl.mm is held to.
//
// These are approximations, and they don't pretend otherwise. The
// reference runs Metal programs with a uniform contract this renderer
// doesn't have; what comes across is each scene's own constants and the
// thing a reader recognises it by -- four northlight ribbons on their
// two-minute clock, five fog ridges, a ten-minute beach day, a six-minute
// orbit, drifting cloud layers with birds crossing them. Palette scenes
// return ink to lay over the pane's canvas. The beach, orbit and test
// card return a mostly absolute picture, because a shoreline tinted by
// an accent wouldn't be a shoreline.
//
// Reduced motion holds each scene at the moment the reference holds it,
// where it names one. Everything is window-space, so panes meet without
// a seam in the field texture.
//
// The scenes run at the display's cadence now, so a pixel can't afford
// work that doesn't depend on the pixel. prepare() files each scene's
// frame constants once -- where the birds are, where the satellites are,
// the deep current's cell offsets -- and the terms that depend only on x
// once a column, which is most of northlight, fogline and silk. What's
// left per pixel is the part that's actually about that pixel. The maths
// is the same maths apart from two stated changes: the lattice hash is
// the smoke's integer hash rather than a sine (every caller passes whole
// numbers, and a sine of a large argument was most of a cloud), so the
// procedural patterns landed in different places, and exponentials stop
// at e^-12, far under one step of the 8-bit texture.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace hanabi::background::fields {

// One sampled column's x-only terms. Only the scene being drawn fills
// its own rows in; the rest stay zero.
struct Column {
    float north_centre[4] = {}, north_w[4] = {}, north_pleat[4] = {};
    Rgba north_ink[4];
    float fog_ridge[5] = {}, fog_centre[2] = {};
    float silk_centre[4] = {}, silk_strand[4] = {};
    float beach_foam[4] = {}, beach_glint = 0, beach_swash = 0;
    float orbit_daylight = 0;
};

struct Inputs {
    float width = 1, height = 1, time = 0;
    float mouse_x = 0, mouse_y = 0;
    bool mouse_inside = false;
    float scroll = 0, stream_rate = 0;
    bool reduced_motion = false, light = false;
    Rgba background, foreground, accent, highlight, attention, success, bubble;
    float lava_intensity = 0.4f;
    // Filled by prepare(), read by the scene it was prepared for.
    float ph = 0;
    struct Bird { float x = 0, y = 0, lift = 0; } birds[18];
    struct Dot { float x = 0, y = 0; } deep_offsets[2][8][8];
    float deep_py[2] = {};  // the y drift each deep layer adds, before /spacing is undone
    float beach_t = 0, beach_horizon = 0, beach_day = 0, beach_dusk = 0;
    float beach_sun_x = 0, beach_sun_y = 0, beach_sun_h = 0;
    Rgba beach_zenith, beach_horizon_c;
    struct Walker { float x = 0, y = 0; } beach_walkers[3];
    struct Satellite { float x = 0, y = 0; } orbit_satellites[5];
    float orbit_t = 0;
    struct LavaBlob {
        float cell_x = 0, cell_y = 0, x = 0, y = 0;
        float stretch = 1, reach = 1;
        Rgba lamp;
    };
    std::vector<LavaBlob> lava_blobs;
    float lava_fg_luminance = 0;
    std::vector<Column> columns;
};

inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline float smooth(float a, float b, float v) {
    const float t = clamp01((v - a) / (b - a));
    return t * t * (3 - 2 * t);
}
inline Rgba mix(Rgba a, Rgba b, float t) {
    t = clamp01(t);
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
            a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}
inline Rgba scale(Rgba c, float k) { return {c.r * k, c.g * k, c.b * k, c.a}; }
inline Rgba add(Rgba a, Rgba b) { return {a.r + b.r, a.g + b.g, a.b + b.b, a.a}; }
// The smoke's integer hash (ui/smoke.h). Every caller passes whole
// numbers -- lattice points, cell indices, figure seeds -- so nothing is
// lost by reading them as integers, and a cloud stops costing a sine a
// lattice corner.
inline float hash(float x, float y) {
    std::uint32_t n = static_cast<std::uint32_t>(static_cast<int>(x)) * 374761393u +
                      static_cast<std::uint32_t>(static_cast<int>(y)) * 668265263u +
                      2246822519u;
    n = (n ^ (n >> 13)) * 1274126177u;
    return static_cast<float>((n ^ (n >> 16)) & 0xffffu) / 65535.0f;
}
// e^-12 is 6e-6, three orders under one step of the 8-bit texture. Most
// of these scenes are distant glows, so most exponentials in a frame are
// this branch.
inline float exp_neg(float v) { return v < -12.0f ? 0.0f : std::exp(v); }
// std::fmod is a library call that handles cases a window coordinate
// never reaches; this is the same answer for finite values.
inline float wrap(float v, float period) {
    return v - period * std::floor(v / period);
}
inline float noise(float x, float y) {
    const float ix = std::floor(x), iy = std::floor(y);
    const float fx = x - ix, fy = y - iy;
    const float ux = fx * fx * (3 - 2 * fx), uy = fy * fy * (3 - 2 * fy);
    const auto at = [](float a, float b, float t) { return a + (b - a) * t; };
    return at(at(hash(ix, iy), hash(ix + 1, iy), ux),
              at(hash(ix, iy + 1), hash(ix + 1, iy + 1), ux), uy);
}
inline float fbm(float x, float y) {
    float sum = 0, amp = 0.5f;
    for (int i = 0; i < 3; ++i) {
        sum += amp * noise(x, y);
        x = x * 2.03f + 17;
        y = y * 2.03f + 9;
        amp *= 0.5f;
    }
    return sum;
}
constexpr float kTau = 6.2831853f;
inline float phase(const Inputs& u, float period, float held) {
    return u.reduced_motion ? held
                            : std::fmod(u.time, period) * kTau / period;
}
inline float band(float d, float w) { const float q = d / w; return exp_neg(-q * q); }
inline float pointer(const Inputs& u, float x, float y, float reach) {
    if (!u.mouse_inside) return 0;
    const float dx = x - u.mouse_x, dy = y - u.mouse_y;
    return exp_neg(-(dx * dx + dy * dy) / (reach * reach));
}


inline float lava_hash(float n) {
    const float v = std::sin(n * 12.9898f) * 43758.5453f;
    return v - std::floor(v);
}
inline float lava_luminance(Rgba c) {
    const auto lin = [](float v) {
        return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    };
    return 0.2126f * lin(c.r) + 0.7152f * lin(c.g) + 0.0722f * lin(c.b);
}

// Everything about this frame that isn't about a particular pixel, plus
// everything about a column that isn't about a particular row. `xs` are
// the window-space x coordinates the renderer will sample, in order, and
// the scene functions take the index into it.
inline void prepare(Preset preset, Inputs& u, const std::vector<float>& xs) {
    u.columns.assign(xs.size(), Column{});
    switch (preset) {
        case Preset::Northlight: {
            u.ph = phase(u, 120, 0.85f);
            for (std::size_t c = 0; c < xs.size(); ++c) {
                const float x = xs[c];
                Column& col = u.columns[c];
                for (int i = 0; i < 4; ++i) {
                    const float lane = static_cast<float>(i);
                    col.north_centre[i] = 55 + lane * 115 +
                        62 * std::sin(x * 0.005f + u.ph + lane * 1.7f) +
                        23 * std::sin(x * 0.014f - u.ph * 2 + lane * 0.9f);
                    col.north_w[i] = 17 + 9 * (0.5f + 0.5f * std::sin(x * 0.009f + u.ph * 3 + lane));
                    col.north_pleat[i] = x * 0.025f - u.ph * 3 + lane * 2;
                    col.north_ink[i] = mix(mix(u.accent, u.highlight,
                        0.5f + 0.5f * std::sin(x * 0.003f - u.ph + lane * 1.3f)),
                        u.bubble, lane * 0.16f);
                }
            }
            break;
        }
        case Preset::DeepCurrent: {
            u.ph = phase(u, 180, 1.1f);
            for (int layer = 0; layer < 2; ++layer) {
                u.deep_py[layer] = 0.18f * std::sin(u.ph + layer);
                for (int mx = 0; mx < 8; ++mx)
                    for (int my = 0; my < 8; ++my) {
                        const float a = hash(mx + layer * 17.0f, static_cast<float>(my)) * kTau;
                        u.deep_offsets[layer][mx][my] = {
                            0.5f + std::sin(a) * 0.26f,
                            0.5f + std::cos(a * 3) * 0.26f + 0.10f * std::sin(u.ph * 2 + a)};
                    }
            }
            break;
        }
        case Preset::Fogline: {
            u.ph = phase(u, 240, 0.7f);
            for (std::size_t c = 0; c < xs.size(); ++c) {
                const float x = xs[c];
                Column& col = u.columns[c];
                for (int i = 0; i < 5; ++i) {
                    const float lane = static_cast<float>(i);
                    col.fog_ridge[i] = 195 + lane * 110 +
                        38 * std::sin(x * 0.004f + lane * 1.7f + u.ph) +
                        16 * std::sin(x * 0.011f - lane + u.ph * 2);
                }
                for (int i = 0; i < 2; ++i)
                    col.fog_centre[i] = 255.0f + i * 265 +
                        65 * std::sin(x * 0.003f + u.ph + i * 2.0f) +
                        24 * std::sin(x * 0.008f - u.ph * 2 + i);
            }
            break;
        }
        case Preset::TidalReef: u.ph = phase(u, 240, 60 * kTau / 240); break;
        case Preset::Lava: {
            // The reference holds reduced motion at 45 seconds into its
            // two-minute clock, rather than at the clock's start.
            const float t = u.reduced_motion ? 45.0f : u.time;
            const float turn = wrap(t, 120.0f) / 120.0f * 6.2832f;
            u.ph = turn;
            u.lava_fg_luminance = lava_luminance(u.foreground);
            // Every blob a pixel in this window could ask about, filed
            // once. A blob's centre, stretch and colour depend only on
            // the clock, and making a pixel re-derive 27 of them through
            // sines cost more than the rest of the lamp together. The
            // pixel still reads only its own nine cells, so the field is
            // the reference's field rather than a wider one.
            constexpr float kCellX = 420.0f, kCellY = 640.0f;
            const int lastX = static_cast<int>(std::floor(u.width / kCellX)) + 1;
            const int lastY = static_cast<int>(std::floor(u.height / kCellY)) + 1;
            for (int cellY = -1; cellY <= lastY; ++cellY)
                for (int cellX = -1; cellX <= lastX; ++cellX) {
                    const float seed = lava_hash(cellX * 7.0f + cellY * 131.0f) * 6.2832f;
                    for (int k = 0; k < 3; ++k) {
                        const float fk = static_cast<float>(k);
                        const float h1 = lava_hash(fk + 1.0f + seed);
                        const float h2 = lava_hash(fk + 17.0f + seed);
                        const float h3 = lava_hash(fk + 43.0f + seed);
                        const float rateY = 1.0f + std::floor(h1 * 2.0f);
                        const float rateX = 1.0f + std::floor(h2 * 2.0f);
                        const float phaseY = h1 * 6.2832f + seed;
                        const float phaseX = h2 * 6.2832f + seed * 0.5f;
                        const float lane = (fk + 0.5f) / 3.0f - 0.5f;
                        const float wave = 0.5f + 0.5f * std::sin(turn * 2.0f + h1 * 6.2832f + 0.35f * fk);
                        const float pulse = 0.5f + 0.5f * std::sin(turn * 3.0f - h2 * 6.2832f);
                        u.lava_blobs.push_back(Inputs::LavaBlob{
                            static_cast<float>(cellX), static_cast<float>(cellY),
                            (cellX + 0.5f) * kCellX + lane * kCellX * 0.5f +
                                90.0f * (0.5f + 0.5f * h3) * std::sin(turn * rateX + phaseX),
                            (cellY + 0.5f) * kCellY +
                                220.0f * (0.6f + 0.4f * h2) * std::sin(turn * rateY + phaseY),
                            1.0f + 0.3f * std::abs(std::cos(turn * rateY + phaseY)),
                            (46.0f + 46.0f * h3) * 2.1f,
                            mix(mix(u.accent, u.highlight, wave), u.attention, 0.35f * pulse)});
                    }
                }
            break;
        }
        case Preset::SilkLoom: {
            u.ph = phase(u, 200, 50 * kTau / 200);
            const float stream = clamp01(u.stream_rate / 40);
            for (std::size_t c = 0; c < xs.size(); ++c) {
                const float x = xs[c];
                Column& col = u.columns[c];
                for (int i = 0; i < 4; ++i) {
                    col.silk_centre[i] = (i + 0.5f) * 150 +
                        std::sin(x * 0.004f + u.ph * (3 + i) + i * 1.7f) * 34;
                    col.silk_strand[i] = 0.72f + 0.28f * std::sin(
                        x * 0.018f - u.ph * (5 + i * 2) + stream * 0.35f);
                }
            }
            break;
        }
        case Preset::Flock: {
            const float t = u.reduced_motion ? 40 : u.time;
            u.ph = t;
            for (int i = 0; i < 18; ++i) {
                const float seed = hash(i * 7.0f, 3);
                const float span = u.width + 240;
                u.birds[i] = {std::fmod(seed * span + t * (24 + seed * 18) + i * 97, span) - 120,
                              50 + hash(i, 9) * u.height * 0.55f +
                                  18 * std::sin(t * 0.25f + i * 1.7f),
                              std::sin(t * 7 + i * 2.3f) * 7};
            }
            break;
        }
        case Preset::Beach: {
            const float ph = u.reduced_motion ? 0.72f : std::fmod(u.time, 600.0f) / 600;
            const float t = u.reduced_motion ? 0.72f * 600 : u.time;
            u.ph = ph;
            u.beach_t = t;
            u.beach_horizon = u.height * 0.34f;  // filed 0.66 from the shore
            const float sun_y = -std::cos(ph * kTau);
            u.beach_sun_h = sun_y;
            u.beach_day = smooth(-0.12f, 0.35f, sun_y);
            u.beach_dusk = 1 - smooth(0, 0.32f, std::abs(sun_y));
            u.beach_zenith = mix(mix(Rgba{0.008f, 0.013f, 0.038f, 1}, {0.07f, 0.19f, 0.42f, 1}, u.beach_day),
                                 {0.10f, 0.08f, 0.25f, 1}, u.beach_dusk * 0.7f);
            u.beach_horizon_c = mix(mix(Rgba{0.030f, 0.040f, 0.078f, 1}, {0.46f, 0.55f, 0.62f, 1}, u.beach_day),
                                    {0.55f, 0.30f, 0.16f, 1}, u.beach_dusk);
            u.beach_sun_x = u.width * (0.5f - 0.45f * std::sin(ph * kTau));
            u.beach_sun_y = u.beach_horizon - sun_y * u.height * 0.22f;
            for (int i = 0; i < 3; ++i)
                u.beach_walkers[i] = {std::fmod(i * u.width * 0.31f + t * (7 + i * 3), u.width + 80) - 40,
                                      u.height * (0.86f + i * 0.035f)};
            for (std::size_t c = 0; c < xs.size(); ++c) {
                const float x = xs[c];
                Column& col = u.columns[c];
                for (int i = 0; i < 4; ++i)
                    col.beach_foam[i] = u.beach_horizon + 24 + i * u.height * 0.10f +
                        10 * std::sin(t * 0.35f + i * 1.8f + x * 0.004f) +
                        18 * (noise(x / 140 + i, t * 0.02f) - 0.5f);
                col.beach_glint = exp_neg(-std::abs(x - u.beach_sun_x) / 90);
                col.beach_swash = u.height * 0.82f + 12 * std::sin(t * 0.35f + x * 0.003f);
            }
            break;
        }
        case Preset::Orbit: {
            const float t = u.reduced_motion ? 180 : u.time;
            u.orbit_t = t;
            u.ph = std::fmod(t, 360.0f) / 360;
            const float cx = u.width * 0.5f, cy = u.height + 1500, radius = 1700;
            for (int i = 0; i < 5; ++i) {
                const float a = t * 0.018f + i * 1.26f;
                u.orbit_satellites[i] = {cx + std::cos(a) * (radius + 45 + i * 18),
                                         cy - std::abs(std::sin(a)) * (radius + 45 + i * 18) + i * 22};
            }
            const float sun = std::sin((u.ph * 2 - 0.25f) * kTau / 2 + 1.5708f);
            for (std::size_t c = 0; c < xs.size(); ++c)
                u.columns[c].orbit_daylight = clamp01(
                    0.5f + sun * 0.8f - xs[c] / std::max(u.width, 1.0f) * 0.25f);
            break;
        }
        default: break;
    }
}

inline Rgba northlight(const Inputs& u, float x, float y, int c) {
    const float bend = pointer(u, x, y, 160) * 18;
    const Column& column = u.columns[c];
    Rgba col = scale(u.accent, 0.012f);
    for (int i = 0; i < 4; ++i) {
        const float d = std::abs(wrap(y - column.north_centre[i] - bend + 280, 560.0f) - 280);
        const float w = column.north_w[i];
        if (d > w * 10) continue;  // both bands are under e^-12 past here
        const float pleat = 0.65f + 0.35f * std::sin(column.north_pleat[i] + y * 0.008f);
        col = add(col, scale(column.north_ink[i],
                             band(d, w) * (0.10f + 0.08f * pleat) +
                                 band(d, w * 2.8f) * 0.035f));
    }
    return col;
}

inline Rgba deep_current(const Inputs& u, float x, float y, int) {
    const float ph = u.ph;
    const float surge = u.reduced_motion ? 0 : clamp01(std::abs(u.scroll) / 900);
    const float near = pointer(u, x, y, 120);
    Rgba col{0, 0, 0, 1};
    for (int layer = 0; layer < 2; ++layer) {
        const float spacing = 132.0f - layer * 28;
        const float px = x / spacing + ph * 1.27f * (1 + layer);
        const float py = y / spacing + u.deep_py[layer];
        const Rgba ink = mix(u.accent, u.highlight, 0.25f + layer * 0.5f);
        const Rgba dot = mix(ink, u.foreground, 0.16f);
        const float weight = layer == 0 ? 0.85f - surge * 0.35f
                                        : 0.45f + surge * 0.35f;
        const float floor_x = std::floor(px), floor_y = std::floor(py);
        col = add(col, scale(ink, 0.02f + 0.025f * noise(x / 300 + layer, y / 300)));
        for (int j = -1; j <= 1; ++j)
            for (int i = -1; i <= 1; ++i) {
                const float cx = floor_x + i, cy = floor_y + j;
                const auto& off = u.deep_offsets[layer]
                    [(static_cast<int>(cx) + 64) & 7][(static_cast<int>(cy) + 64) & 7];
                const float dx = (px - cx - off.x) * spacing;
                const float dy = (py - cy - off.y) * spacing;
                const float d2 = dx * dx + dy * dy;
                if (d2 > 2640) continue;  // the wide halo is e^-12 here
                col = add(col, scale(dot,
                                     weight * (exp_neg(-d2 / (18.0f + layer * 10)) *
                                                   (0.35f + near * 0.15f) +
                                               exp_neg(-d2 / 220) * 0.05f)));
            }
    }
    return col;
}

inline Rgba fogline(const Inputs& u, float x, float y, int c) {
    const Column& column = u.columns[c];
    const float scroll = u.reduced_motion ? 0 : std::clamp(u.scroll, -2000.0f, 2000.0f);
    const auto repeat = [](float v) { return wrap(v + 160, 840.0f); };
    Rgba col = scale(u.accent, 0.03f);
    for (int i = 0; i < 5; ++i) {
        const float lane = static_cast<float>(i);
        const float ry = repeat(y + scroll * (0.006f + lane * 0.006f));
        const float margin = smooth(24, 96, ry) * (1 - smooth(744, 816, ry));
        const float d = ry - column.fog_ridge[i];
        const Rgba ink = mix(u.accent, u.bubble, lane * 0.2f);
        col = add(col, scale(ink, smooth(-3, 5, d) * margin * (0.06f + lane * 0.015f)));
        col = add(col, scale(mix(ink, u.highlight, 0.35f),
                             exp_neg(-d * d / 180) * margin * 0.07f));
    }
    const float cleared = 1 - pointer(u, x, y, 140) * 0.65f;
    for (int i = 0; i < 2; ++i) {
        const float ry = repeat(y + scroll * (0.012f + i * 0.010f));
        const float d = ry - column.fog_centre[i];
        col = add(col, scale(mix(u.highlight, u.accent, 0.35f),
                             exp_neg(-d * d / 3600) * cleared * 0.09f));
    }
    return col;
}

inline Rgba tidal(const Inputs& u, float x, float y, int) {
    const float ph = u.ph;
    float px = x, py = y;
    if (u.mouse_inside) {
        const float dx = x - u.mouse_x, dy = y - u.mouse_y;
        const float d = std::sqrt(dx * dx + dy * dy) + 0.001f;
        const float pull = exp_neg(-d / 300) * 18;
        px += dx / d * pull;
        py += dy / d * pull;
    }
    const float warp = noise(px / 260 + ph * 2, py / 260 - ph) * 0.65f +
                       noise(px / 97 - ph, py / 97 - ph * 3) * 0.35f;
    const float qx = px + (warp - 0.5f) * 46, qy = py + (warp - 0.5f) * 46;
    const float wave = std::sin(qx * 0.021f + ph * 6 + warp * 4) * 0.34f +
                       std::sin((qx * 0.6f + qy) * 0.017f - ph * 4) * 0.33f +
                       std::sin((qy - qx * 0.4f) * 0.013f + ph * 2) * 0.33f;
    const float crest = 0.5f + 0.5f * wave;
    const float caustic = crest * crest * crest;
    const float deep = noise(qx / 520 + 7, qy / 520 + 7);
    return add(scale(mix(u.accent, u.highlight, deep), 0.16f + 0.14f * deep),
               scale(mix(u.success, u.foreground, 0.25f), caustic * 0.30f));
}

inline Rgba silk(const Inputs& u, float x, float y, int c) {
    const float ph = u.ph;
    const Column& column = u.columns[c];
    const float stream = clamp01(u.stream_rate / 40);
    const float bend = noise(x / 360 + ph, y / 360 - ph * 2) - 0.5f;
    float weave = 0, tone = 0;
    for (int i = 0; i < 4; ++i) {
        const float centre = column.silk_centre[i] + bend * 90;
        const float lane = wrap(y + centre, 600.0f);
        const float d = std::abs(lane - 300) / 52;
        const float strand = exp_neg(-d * d) * column.silk_strand[i];
        weave += strand;
        tone += strand * (i / 3.0f);
    }
    const float cross = 0.5f + 0.5f * std::sin((x + y) * 0.011f + ph * 4 + bend * 5);
    const Rgba low = mix(u.accent, u.bubble, cross);
    const Rgba high = mix(u.highlight, u.success, tone / std::max(weave, 0.0001f));
    return scale(mix(low, high, clamp01(weave)), weave * 0.27f * (1 + stream * 0.15f));
}

inline float segment(float x, float y, float ax, float ay, float bx, float by) {
    const float dx = bx - ax, dy = by - ay;
    const float t = clamp01(((x - ax) * dx + (y - ay) * dy) / std::max(dx * dx + dy * dy, 0.001f));
    const float px = x - ax - dx * t, py = y - ay - dy * t;
    return std::sqrt(px * px + py * py);
}

inline Rgba flock(const Inputs& u, float x, float y, int, Rgba base) {
    const float t = u.ph;
    const float down = clamp01(y / 900);
    Rgba col = add(base, scale(mix(u.foreground, u.accent, 0.5f),
                               0.18f * (1 - down) * (1 - down)));
    constexpr float scales[3] = {420, 260, 150};
    constexpr float drift[3][2] = {{3, 0.4f}, {5.5f, -0.6f}, {8, 0.9f}};
    constexpr float floors[3] = {0.46f, 0.52f, 0.58f};
    constexpr float weights[3] = {0.30f, 0.19f, 0.12f};
    const Rgba cloud = mix(base, mix(u.foreground, u.highlight, 0.4f), 0.55f);
    for (int i = 0; i < 3; ++i) {
        const float d = fbm((x + drift[i][0] * t) / scales[i] + i * 31,
                            (y + drift[i][1] * t) / scales[i] + i * 17);
        col = mix(col, cloud, smooth(floors[i], floors[i] + 0.28f, d) * weights[i] * 1.6f);
    }
    // Birds cross on long loops at the reference's small scale. A dark
    // body and two flapping wings are all that reads at eight points.
    for (int i = 0; i < 18; ++i) {
        const float bx = u.birds[i].x, by = u.birds[i].y;
        if (std::abs(x - bx) > 24 || std::abs(y - by) > 24) continue;
        const float lift = u.birds[i].lift;
        const float body = segment(x, y, bx - 8, by, bx + 8, by - 1);
        const float wing = std::min(segment(x, y, bx, by, bx - 7, by - 4 - lift),
                                    segment(x, y, bx + 1, by, bx - 4, by + 5 + lift * 0.6f));
        const float a = (1 - smooth(1.2f, 2.8f, std::min(body, wing))) * 0.72f;
        col = mix(col, {0.04f, 0.04f, 0.06f, 1}, a);
        const float beak = segment(x, y, bx + 7, by - 1, bx + 11, by);
        col = mix(col, {0.65f, 0.36f, 0.10f, 1}, (1 - smooth(0.8f, 2.0f, beak)) * 0.8f);
    }
    col.a = 1;
    return col;
}

inline Rgba beach(const Inputs& u, float x, float y, int c) {
    const float t = u.beach_t;
    const float horizon = u.beach_horizon;
    const float sun_y = u.beach_sun_h;
    const float day = u.beach_day, dusk = u.beach_dusk;
    const Rgba& zenith = u.beach_zenith;
    const Rgba& horizon_c = u.beach_horizon_c;
    const float sun_x = u.beach_sun_x, sun_py = u.beach_sun_y;
    const Column& column = u.columns[c];
    Rgba col;
    if (y < horizon) {
        col = mix(horizon_c, zenith, clamp01((horizon - y) / std::max(horizon, 1.0f) * 1.4f));
        const float cloud = fbm((x + t * 4) / 260, y / 180);
        col = mix(col, mix(horizon_c, {1, 1, 1, 1}, 0.35f),
                  smooth(0.52f, 0.78f, cloud) * (0.15f + day * 0.35f));
        const float d = std::sqrt((x - sun_x) * (x - sun_x) + (y - sun_py) * (y - sun_py));
        col = add(col, scale(mix(Rgba{1, 0.97f, 0.90f, 1}, {1, 0.55f, 0.22f, 1}, dusk),
                             exp_neg(-d / 130) * 0.35f * smooth(-0.25f, 0.15f, sun_y)));
        col = mix(col, {1, 0.85f, 0.55f, 1},
                  (1 - smooth(24, 30, d)) * smooth(-0.1f, 0.1f, sun_y));
        const float star = hash(std::floor(x / 18), std::floor(y / 18));
        if (star > 0.982f) col = add(col, scale(Rgba{1, 1, 1, 1}, (1 - day) * 0.5f));
    } else if (y < u.height * 0.82f) {
        const float depth = (y - horizon) / (u.height * 0.48f);
        col = mix(mix(Rgba{0.02f, 0.08f, 0.14f, 1}, {0.05f, 0.30f, 0.42f, 1}, day),
                  {0.02f, 0.18f, 0.24f, 1}, depth * 0.5f);
        col = mix(col, horizon_c, dusk * 0.25f);
        float foam = 0;
        for (int i = 0; i < 4; ++i)
            foam += exp_neg(-std::abs(y - column.beach_foam[i]) / 4) * (0.35f + i * 0.15f);
        const float glint = column.beach_glint *
                            (0.4f + noise(x / 22, y / 8 - t * 0.2f));
        col = add(col, scale(mix(Rgba{1, 0.97f, 0.90f, 1}, {1, 0.55f, 0.22f, 1}, dusk),
                             glint * 0.18f * (0.2f + day)));
        col = mix(col, {0.85f, 0.88f, 0.88f, 1}, clamp01(foam) * (0.25f + day * 0.45f));
    } else {
        const float wet = smooth(u.height * 0.82f, u.height * 0.90f, y);
        col = mix(mix(Rgba{0.10f, 0.09f, 0.07f, 1}, {0.55f, 0.48f, 0.36f, 1}, day),
                  mix(Rgba{0.16f, 0.13f, 0.09f, 1}, {0.82f, 0.72f, 0.52f, 1}, day), wet);
        col = mix(col, horizon_c, dusk * 0.18f);
        col = mix(col, {0.9f, 0.9f, 0.88f, 1},
                  exp_neg(-std::abs(y - column.beach_swash) / 5) * 0.45f * (0.3f + day * 0.7f));
    }
    // One palm at the left, three walkers on the shore: silhouettes are
    // the honest CPU version of the reference's modelled figures. Each
    // figure only asks the pixels it could reach.
    if (x < u.width * 0.16f + u.height * 0.20f && y > u.height * 0.25f) {
    const float trunk = segment(x, y, u.width * 0.10f, u.height * 0.98f,
                                u.width * 0.16f, u.height * 0.42f);
    float palm = 1 - smooth(3, 7, trunk);
    for (int i = 0; i < 6; ++i) {
        const float a = -0.4f + i * 0.55f;
        const float ex = u.width * 0.16f + std::cos(a) * u.height * 0.18f;
        const float ey = u.height * 0.42f - std::sin(a) * u.height * 0.10f + u.height * 0.05f;
        palm = std::max(palm, 1 - smooth(1.5f, 4.0f,
                                         segment(x, y, u.width * 0.16f, u.height * 0.42f, ex, ey)));
    }
    col = mix(col, {0.03f, 0.05f, 0.03f, 1}, palm * 0.9f);
    }
    if (y > u.height * 0.80f) for (int i = 0; i < 3; ++i) {
        const float wx = u.beach_walkers[i].x, wy = u.beach_walkers[i].y;
        if (std::abs(x - wx) > 12) continue;
        const float body = segment(x, y, wx, wy - 18, wx, wy);
        const float head = std::sqrt((x - wx) * (x - wx) + (y - wy + 22) * (y - wy + 22));
        const float a = std::max(1 - smooth(1.5f, 3.5f, body), 1 - smooth(3, 5, head));
        col = mix(col, {0.05f, 0.04f, 0.04f, 1}, a * 0.85f);
    }
    return col;
}

inline Rgba orbit(const Inputs& u, float x, float y, int c, Rgba base) {
    const float t = u.orbit_t;
    const float cx = u.width * 0.5f, cy = u.height + 1500, radius = 1700;
    const float dx = x - cx, dy = y - cy;
    const float d = std::sqrt(dx * dx + dy * dy);
    const float daylight = u.columns[c].orbit_daylight;
    Rgba col = mix(base, {0.008f, 0.012f, 0.030f, 1}, 0.85f);
    const float cell = hash(std::floor(x / 64), std::floor(y / 64));
    const float sx = (std::floor(x / 64) + 0.2f + 0.6f * hash(std::floor(x / 64) + 7, std::floor(y / 64))) * 64;
    const float sy = (std::floor(y / 64) + 0.2f + 0.6f * hash(std::floor(x / 64), std::floor(y / 64) + 13)) * 64;
    if (cell > 0.58f)
        col = add(col, scale(Rgba{1, 1, 1, 1},
                             exp_neg(-((x - sx) * (x - sx) + (y - sy) * (y - sy)) / 4) * 0.7f));
    if (d < radius) {
        const float sx2 = x + t * 3, sy2 = y * 2.2f;
        const float land_f = noise(sx2 / 800, sy2 / 800) * 0.62f +
                             noise(sx2 / 380 + 7, sy2 / 380) * 0.20f +
                             noise(sx2 / 520 + 3, sy2 / 520) * 0.14f +
                             noise(sx2 / 170 + 5, sy2 / 170) * 0.06f;
        const float land = smooth(0.59f, 0.63f, land_f);
        Rgba surface = mix(mix(Rgba{0.015f, 0.05f, 0.11f, 1}, {0.04f, 0.22f, 0.42f, 1}, daylight),
                           mix(Rgba{0.03f, 0.05f, 0.025f, 1}, {0.16f, 0.30f, 0.13f, 1}, daylight), land);
        const float cloud = fbm((x + t * 7) / 240, y / 160);
        surface = mix(surface, mix(Rgba{0.05f, 0.06f, 0.08f, 1}, {0.85f, 0.88f, 0.92f, 1}, daylight),
                      smooth(0.50f, 0.75f, cloud) * 0.45f);
        const float city = hash(std::floor(sx2 / 18), std::floor(sy2 / 18));
        if (city > 0.62f)
            surface = add(surface, scale(Rgba{1, 0.75f, 0.35f, 1},
                                         land * (1 - daylight) * 0.35f));
        col = surface;
    }
    const float limb = std::abs(d - radius);
    col = add(col, scale(Rgba{0.35f, 0.65f, 1, 1},
                         exp_neg(-limb / 110) * 0.18f + exp_neg(-limb / 5) * 0.45f));
    if (limb < 260) for (int i = 0; i < 5; ++i) {
        const float px = u.orbit_satellites[i].x, py = u.orbit_satellites[i].y;
        const float dd = (x - px) * (x - px) + (y - py) * (y - py);
        col = add(col, scale(Rgba{1, 1, 1, 1}, exp_neg(-dd / 18) * 0.8f));
    }
    return col;
}

inline Rgba test_card(const Inputs& u, float x, float y, int) {
    const float drift = u.reduced_motion ? 0 : u.time * 16;
    const float px = x + drift, py = y + drift * 0.5f;
    const int cx = static_cast<int>(std::floor(px / 64)), cy = static_cast<int>(std::floor(py / 64));
    constexpr Rgba palette[8] = {
        {1, 0.08f, 0.58f, 1}, {0, 1, 1, 1}, {1, 1, 1, 1}, {1, 0.95f, 0, 1},
        {0.02f, 0.02f, 0.03f, 1}, {1, 0.32f, 0.02f, 1}, {0.16f, 0.32f, 1, 1},
        {0.18f, 0.9f, 0.32f, 1}};
    Rgba col = palette[((cx & 3) + ((cy & 1) << 2)) & 7];
    const float gx = std::abs(std::fmod(px, 64.0f)), gy = std::abs(std::fmod(py, 64.0f));
    if (gx < 3 || gy < 3) col = {1, 1, 1, 1};
    if (x < 6 || y < 6 || x > u.width - 6 || y > u.height - 6) col = {1, 0.95f, 0, 1};
    return col;
}

// The lava lamp, at the reference's own numbers.
//
// This one is not an approximation in the way the scenes above are. The
// lamp is the backdrop a reader can name when it's wrong -- blobs that
// restart at a pane, a lamp washed to grey by a scrim nobody filed, a
// bright core under a timestamp -- so its arithmetic comes across whole:
// window-space cells of 420x640 points, three blobs a cell over the nine
// cells around the pixel, the 0.40 everyday ceiling on the lit colour,
// and the composited pixel capped so body text keeps 4.6:1 on it. The
// lamp keeps 40% of every pixel at the balanced strength and the pane's
// ground keeps the other 60%; there is no scrim over it, because the
// share and the cap already are the legibility rule.
//
// Nothing here reads a thread. One lamp and one clock serve every pane,
// so two panes in one theme meet with no seam and a themed pane shows
// the same blobs in its own colours.
namespace lava_detail {
inline Rgba bounded(Rgba c) {
    c.r = std::max(c.r, 0.0f); c.g = std::max(c.g, 0.0f); c.b = std::max(c.b, 0.0f);
    const float peak = std::max({c.r, c.g, c.b});
    if (peak > 0.4f) { c.r *= 0.4f / peak; c.g *= 0.4f / peak; c.b *= 0.4f / peak; }
    return c;
}
inline float linear(float c) {
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}
inline float srgb(float c) {
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(std::max(c, 0.0f), 1.0f / 2.4f) - 0.055f;
}
inline Rgba linear(Rgba c) { return {linear(c.r), linear(c.g), linear(c.b), 1.0f}; }
inline Rgba srgb(Rgba c) { return {srgb(c.r), srgb(c.g), srgb(c.b), 1.0f}; }
inline float luminance(Rgba c) {
    const Rgba l = linear(c);
    return 0.2126f * l.r + 0.7152f * l.g + 0.0722f * l.b;
}
}  // namespace lava_detail

inline Rgba lava(const Inputs& u, float x, float y) {
    using namespace lava_detail;
    const float homeX = std::floor(x / 420.0f), homeY = std::floor(y / 640.0f);
    float bodySum = 0.0f, heatSum = 0.0f;
    Rgba tintSum{0, 0, 0, 1};
    for (const Inputs::LavaBlob& blob : u.lava_blobs) {
        if (std::abs(blob.cell_x - homeX) > 1.0f ||
            std::abs(blob.cell_y - homeY) > 1.0f)
            continue;
        const float dx = x - blob.x;
        const float dy = (y - blob.y) / blob.stretch;
        const float q = dx * dx + dy * dy;
        const float kk = std::max(0.0f, 1.0f - q / (blob.reach * blob.reach));
        const float weight = kk * kk * kk * 2.5f;
        const float heatK = std::max(0.0f, 1.0f - q / (440.0f * 440.0f));
        const float heatW = heatK * heatK;
        bodySum += weight;
        heatSum += heatW;
        const float w = weight + heatW * 0.05f;
        tintSum.r += blob.lamp.r * w;
        tintSum.g += blob.lamp.g * w;
        tintSum.b += blob.lamp.b * w;
    }
    const Rgba bg = u.background;
    const float denom = std::max(bodySum + heatSum * 0.05f, 1e-4f);
    const Rgba tint{tintSum.r / denom, tintSum.g / denom, tintSum.b / denom, 1.0f};
    const float body = smooth(1.0f - 0.22f, 1.0f + 0.22f, bodySum);
    const float rim = body * std::exp(-std::max(bodySum - 1.0f, 0.0f) * 0.6f);
    const float halo = 0.55f * (1.0f - std::exp(-bodySum * 1.2f));
    const float heat = 0.16f * (1.0f - std::exp(-heatSum));
    const float glow = 0.25f * halo * (1.0f - body);
    const float coverage = clamp01(std::max(body, halo + heat));
    const float intensity = std::clamp(u.lava_intensity, 0.01f, 1.0f);
    Rgba lit = bounded(scale(tint, (0.7f + 0.45f * rim + glow) * intensity));
    lit = scale(lit, 1.0f / intensity);
    const Rgba col = mix(bg, lit, coverage);
    // The pixel a reader gets: the lamp's share over the ground's, then
    // capped against the body ink. Dark ink lightens the pixel toward
    // white and light ink darkens it toward black, in linear luminance,
    // so the hue survives as far as the move allows.
    Rgba effective{col.r * intensity + bg.r * (1.0f - intensity),
                   col.g * intensity + bg.g * (1.0f - intensity),
                   col.b * intensity + bg.b * (1.0f - intensity), 1.0f};
    const float fgLum = u.lava_fg_luminance;
    const float effLum = luminance(effective);
    constexpr float kContrastTarget = 4.6f;
    if (fgLum <= 0.18f) {
        const float need = kContrastTarget * (fgLum + 0.05f) - 0.05f;
        if (effLum < need) {
            const float t = clamp01((need - effLum) / std::max(1.0f - effLum, 1e-4f));
            effective = srgb(mix(linear(effective), Rgba{1, 1, 1, 1}, t));
        }
    } else {
        const float need = (fgLum + 0.05f) / kContrastTarget - 0.05f;
        if (effLum > need && effLum > 1e-4f)
            effective = srgb(scale(linear(effective), clamp01(need / effLum)));
    }
    effective.r = clamp01(effective.r);
    effective.g = clamp01(effective.g);
    effective.b = clamp01(effective.b);
    effective.a = 1.0f;
    return effective;
}

}  // namespace hanabi::background::fields
