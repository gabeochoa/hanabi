#pragma once

// "Lights in smoke", as arithmetic.
//
// The reference runs this as a fragment program in backing pixels, in
// window coordinates, on one clock for every thread: domain-warped smoke
// carried by the wake of three wide lights, the lights one hue in three
// shades, and the whole ink fitted into the room above the pane's ground
// by its bound (a 0.40 ceiling, tint 0.75, ground constants 0.35 and
// 0.65). Hanabi has no custom-shader path through afterhours, so the
// same field is evaluated on the CPU into a texture the shell rewrites
// in place (ecs/shell_chrome.h), at the display's cadence and off the
// frame thread.
//
// The arithmetic comes across whole rather than approximately, because
// the approximation this replaced had been tuned by eye against a window
// that also wore a 30% veil the reference never puts over a pane. Two
// wrongs read close in one theme and nowhere else. Nothing here reads a
// thread or the window's height: a pixel depends on where it stands in
// the window, the clock, and the pane's palette.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "color_math.h"

namespace hanabi::smoke {

using theme::color::Rgb;

struct Palette {
    Rgb canvas;
    Rgb accent;
    Rgb foreground;
    Rgb muted;
    bool dark = true;
};

namespace detail {

inline double fract(double v) { return v - std::floor(v); }
inline Rgb mix(Rgb a, Rgb b, double t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
            a.b + (b.b - a.b) * t};
}
inline double smoothstep(double a, double b, double v) {
    const double t = std::clamp((v - a) / (b - a), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

struct Vec { double x = 0, y = 0; };
inline Vec add(Vec a, Vec b) { return {a.x + b.x, a.y + b.y}; }
inline Vec sub(Vec a, Vec b) { return {a.x - b.x, a.y - b.y}; }
inline Vec scaled(Vec a, double k) { return {a.x * k, a.y * k}; }

inline double hash(Vec p) {
    double qx = fract(p.x * 0.1031), qy = fract(p.y * 0.1030);
    double qz = fract(p.x * 0.0973);
    const double d = qx * (qy + 33.33) + qy * (qz + 33.33) + qz * (qx + 33.33);
    qx += d; qy += d; qz += d;
    return fract((qx + qy) * qz);
}
inline double noise(Vec p) {
    const Vec i{std::floor(p.x), std::floor(p.y)};
    const Vec f{fract(p.x), fract(p.y)};
    const Vec w{f.x * f.x * (3.0 - 2.0 * f.x), f.y * f.y * (3.0 - 2.0 * f.y)};
    const double a = hash(i), b = hash({i.x + 1, i.y});
    const double c = hash({i.x, i.y + 1}), d = hash({i.x + 1, i.y + 1});
    const auto at = [](double lo, double hi, double t) { return lo + (hi - lo) * t; };
    return at(at(a, b, w.x), at(c, d, w.x), w.y);
}
inline double fbm(Vec p, int octaves) {
    double sum = 0.0, amplitude = 0.5;
    for (int o = 0; o < octaves; ++o) {
        sum += amplitude * noise(p);
        p = {p.x * 2.07 + 13.0, p.y * 2.07 + 7.0};
        amplitude *= 0.5;
    }
    return sum;
}
inline Vec warp(Vec p) {
    return {fbm(p, 4) - 0.5, fbm(add(p, {5.2, 1.3}), 4) - 0.5};
}
inline double density(Vec g, double turn) {
    const Vec drift{1700.0 * std::sin(turn), -660.0 * std::cos(turn)};
    const Vec moved = add(g, drift);
    const Vec p{moved.x / 340.0 / 1.4, moved.y / 340.0};
    const Vec breath{std::sin(turn * 2.0 + 1.0), std::cos(turn * 2.0)};
    const Vec q = warp(add(p, scaled(breath, 0.7)));
    const Vec r = warp(add(add(add(p, scaled(q, 2.4)), {1.7, 9.2}),
                           scaled({breath.y, breath.x}, 0.4)));
    return smoothstep(0.30, 0.80, fbm(add(p, scaled(r, 2.4)), 5));
}

inline constexpr std::array<Vec, 3> kCell{{{760, 520}, {640, 700}, {900, 600}}};
inline constexpr std::array<Vec, 3> kRoam{{{220, 140}, {180, 220}, {260, 160}}};
inline constexpr std::array<Vec, 3> kCycles{{{25, 19}, {20, 29}, {16, 23}}};
inline constexpr double kPeriodS = 1200.0;
inline constexpr double kLightRate = 2.0;
inline constexpr double kTurnPerS = kLightRate * 6.2832 / kPeriodS;

struct Light { Vec wander; Vec velocity; };
inline Light light(int l, double turn) {
    const double seed = l * 2.1;
    const Vec cycles = kCycles[static_cast<std::size_t>(l)];
    const Vec phase{turn * cycles.x + seed, turn * cycles.y + seed * 1.7};
    const Vec roam = kRoam[static_cast<std::size_t>(l)];
    return {{roam.x * std::sin(phase.x), roam.y * std::cos(phase.y)},
            {roam.x * cycles.x * std::cos(phase.x) * kTurnPerS,
             roam.y * cycles.y * -std::sin(phase.y) * kTurnPerS}};
}
inline Vec nearest(Vec g, int l, const Light& s) {
    const Vec cell = kCell[static_cast<std::size_t>(l)];
    return {std::floor((g.x - s.wander.x) / cell.x - 0.5) + 0.5,
            std::floor((g.y - s.wander.y) / cell.y - 0.5) + 0.5};
}
inline double glow(Vec g, int l, const Light& s) {
    const Vec cell = kCell[static_cast<std::size_t>(l)];
    const Vec near = nearest(g, l, s);
    double out = 0.0;
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            const Vec local = sub(g, add({(near.x + i) * cell.x, (near.y + j) * cell.y},
                                         s.wander));
            out += std::exp(-(local.x * local.x + local.y * local.y) /
                            (360.0 * 360.0) * 1.65);
        }
    return out;
}
inline Vec flow(Vec g, int l, double turn) {
    const Light s = light(l, turn);
    const Vec cell = kCell[static_cast<std::size_t>(l)];
    const Vec near = nearest(g, l, s);
    Vec out{};
    const double speed = std::sqrt(s.velocity.x * s.velocity.x +
                                   s.velocity.y * s.velocity.y);
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            const Vec r = sub(g, add({(near.x + i) * cell.x, (near.y + j) * cell.y},
                                     s.wander));
            const double w = std::exp(-(r.x * r.x + r.y * r.y) / (240.0 * 240.0));
            const Vec spin{-r.y / 240.0 * speed * 1.4, r.x / 240.0 * speed * 1.4};
            out = add(out, scaled(add(scaled(s.velocity, 2.0), spin), w));
        }
    return out;
}

// The bound every everyday scene shares: the ink's peak is capped at
// 0.40, then the hue is fitted into the room above the ground rather
// than clipped, with a light ground keeping 75% of the tint.
inline Rgb bounded(Rgb ground, Rgb ink) {
    constexpr double kCeiling = 0.40, kTint = 0.75;
    const Rgb g{std::clamp(ground.r, 0.0, 1.0), std::clamp(ground.g, 0.0, 1.0),
                std::clamp(ground.b, 0.0, 1.0)};
    Rgb i{std::max(ink.r, 0.0), std::max(ink.g, 0.0), std::max(ink.b, 0.0)};
    double peak = std::max({i.r, i.g, i.b});
    if (peak > kCeiling) {
        i = {i.r * kCeiling / peak, i.g * kCeiling / peak, i.b * kCeiling / peak};
        peak = kCeiling;
    }
    const Rgb hue = peak > 1e-5 ? Rgb{i.r / peak, i.g / peak, i.b / peak} : g;
    const double luma = 0.2126 * g.r + 0.7152 * g.g + 0.0722 * g.b;
    const double light = smoothstep(0.35, 0.65, luma);
    const double k = peak * (1.0 + (kTint - 1.0) * light);
    const Rgb away{(hue.r - g.r) * k, (hue.g - g.g) * k, (hue.b - g.b) * k};
    const double top = std::max({g.r, g.g, g.b});
    const double cap = std::max(kCeiling, top * (1.0 + kCeiling));
    const double fit = std::min({1.0, (cap - g.r) / std::max(away.r, 1e-5),
                                 (cap - g.g) / std::max(away.g, 1e-5),
                                 (cap - g.b) / std::max(away.b, 1e-5)});
    return {g.r + away.r * fit, g.g + away.g * fit, g.b + away.b * fit};
}

}  // namespace detail

// The field at a window point. `scale` is backing pixels per point,
// because the reference sizes every scene but the lava lamp in backing
// pixels; `time` is seconds on the shared clock, held at zero under
// reduced motion by the caller.
inline Rgb field(double x, double y, double scale, const Palette& p,
                 double time) {
    using namespace detail;
    const Vec g{x * scale, y * scale};
    const double turn = (time - std::floor(time / kPeriodS) * kPeriodS) /
                        kPeriodS * 6.2832;
    Vec carried{};
    for (int l = 0; l < 3; ++l) carried = add(carried, flow(g, l, turn * kLightRate));
    const double length = std::sqrt(carried.x * carried.x + carried.y * carried.y);
    const Vec bounded_flow = scaled(carried, 1.0 / (1.0 + length / 140.0));
    const double smoke = density(sub(g, bounded_flow), turn);
    const std::array<Rgb, 3> inks{{p.accent, mix(p.accent, p.foreground, 0.35),
                                   mix(p.accent, p.muted, 0.5)}};
    Rgb ink = mix(p.foreground, p.accent, 0.4);
    ink = {ink.r * smoke * 0.12, ink.g * smoke * 0.12, ink.b * smoke * 0.12};
    for (int l = 0; l < 3; ++l) {
        const double k = glow(g, l, light(l, turn * kLightRate)) * 0.85 *
                         (0.22 + 0.78 * smoke);
        ink.r += inks[static_cast<std::size_t>(l)].r * k;
        ink.g += inks[static_cast<std::size_t>(l)].g * k;
        ink.b += inks[static_cast<std::size_t>(l)].b * k;
    }
    return bounded(p.canvas, ink);
}

}  // namespace hanabi::smoke
