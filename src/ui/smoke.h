#pragma once

// "Lights in smoke", as arithmetic.
//
// The reference runs a Metal shader through the window frame, the gutters
// and the pane bodies, bounded to a 0.40 ceiling with tint 0.75 and ground
// constants 0.35 dark / 0.65 light. Its three lights are one hue in three
// shades -- the accent, the accent mixed 35% toward foreground, and the
// accent mixed 50% toward muted -- with the smoke ink mixing foreground
// toward accent at 0.4. Hanabi has no custom-shader path through
// afterhours, so the same field is evaluated on the CPU into one texture
// the shell rewrites in place (ecs/shell_chrome.h), at the display's
// cadence and off the frame thread. A pixel depends on the thread hash and the clock, the
// way the reference's does; nothing over it has a single hex, and the
// probes that check flat fills run with the backdrop off.

#include <algorithm>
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

inline double hash2(int x, int y, int s) {
    // Unsigned throughout: the wrap is the hash, and in signed arithmetic
    // it was undefined behaviour on the first cell past x=5 -- UBSan's first
    // catch when the sanitized build landed. The bits are the same.
    std::uint32_t n = static_cast<std::uint32_t>(x) * 374761393u +
                      static_cast<std::uint32_t>(y) * 668265263u +
                      static_cast<std::uint32_t>(s) * 2246822519u;
    n = (n ^ (n >> 13)) * 1274126177u;
    return static_cast<double>((n ^ (n >> 16)) & 0xffffu) / 65535.0;
}

inline double noise(double x, double y, int s) {
    const int ix = static_cast<int>(std::floor(x));
    const int iy = static_cast<int>(std::floor(y));
    double fx = x - ix;
    double fy = y - iy;
    fx = fx * fx * (3.0 - 2.0 * fx);
    fy = fy * fy * (3.0 - 2.0 * fy);
    const double a = hash2(ix, iy, s), b = hash2(ix + 1, iy, s);
    const double c = hash2(ix, iy + 1, s), d = hash2(ix + 1, iy + 1, s);
    return a + (b - a) * fx + (c - a) * fy + (a - b - c + d) * fx * fy;
}

inline double fbm(double x, double y, int s) {
    double v = 0.0, a = 0.55;
    for (int i = 0; i < 5; ++i) {
        v += a * noise(x, y, s + i * 7);
        x = x * 2.03 + 13.7;
        y = y * 2.03 + 7.3;
        a *= 0.5;
    }
    return v / 1.065;
}

inline Rgb mix(Rgb a, Rgb b, double t) {
    t = std::clamp(t, 0.0, 1.0);
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
            a.b + (b.b - a.b) * t};
}

}  // namespace detail

// The field at a window point. `height` sets the scale, so the smoke keeps
// its size when the window widens; `time` is seconds and moves it slowly.
inline Rgb field(double x, double y, double height, const Palette& p,
                 double time, std::uint32_t thread_hash) {
    using namespace detail;
    const int seed = static_cast<int>((thread_hash >> 8) & 0x3ffu) + 3;
    const double px = x / std::max(1.0, height) * 1.4;
    const double py = y / std::max(1.0, height) * 1.4;
    const double t = time;
    const double q = fbm(px * 1.6 + t * 0.010, py * 1.6, seed);
    const double r = fbm(px * 1.6 + 5.2 - t * 0.008, py * 1.6 + 1.3, seed + 31);
    const double n = fbm(px * 2.2 + (q - 0.5) * 2.4 + t * 0.015,
                         py * 2.2 + (r - 0.5) * 2.4, seed + 57);
    const double wisp = fbm(px * 3.1 + (n - 0.5) * 4.0,
                            py * 3.1 + (q - 0.5) * 4.0, seed + 91);
    const double ridged = 1.0 - std::abs(2.0 * wisp - 1.0);
    const double tendril = std::pow(std::max(0.0, ridged - 0.68) / 0.32, 2.0);

    const Rgb light1 = p.accent;
    const Rgb light2 = mix(p.accent, p.foreground, 0.35);
    const Rgb light3 = mix(p.accent, p.muted, 0.50);
    const Rgb ink = mix(p.foreground, p.accent, 0.40);
    (void)light1;
    if (p.dark) {
        // Lifted against a real reference window, not a flat probe: the
        // old weights put the pane ground about fifteen units a channel
        // under it once the 30% bed veil landed, and the whole window
        // read murky slate with the smoke on.
        Rgb c = mix(p.canvas, light2, 0.30 + 0.42 * n);
        c = mix(c, light3, std::max(0.0, q - 0.55) * 0.35);
        c = mix(c, p.canvas, tendril * 0.26);
        c = mix(c, ink, std::pow(std::max(0.0, n - 0.70) / 0.30, 2.0) * 0.12);
        return c;
    }
    // A light theme's shader stays a tint: the bound fits the ink into the
    // room above the ground rather than clipping it. The tint carries
    // the accent's blue, though -- mixing mostly toward the canvas made
    // Day grey where the reference window is pale blue.
    const Rgb sky = mix(light1, Rgb{1.0, 1.0, 1.0}, 0.58);
    const Rgb pale = mix(sky, p.canvas, 0.25);
    Rgb c = mix(p.canvas, pale, 0.25 + 0.55 * n);
    c = mix(c, mix(sky, p.canvas, 0.35), std::max(0.0, q - 0.50) * 0.8);
    c = mix(c, p.canvas, tendril * 0.34);
    return c;
}

}  // namespace hanabi::smoke
