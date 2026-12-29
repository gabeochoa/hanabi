#pragma once

// ---------------------------------------------------------------------------
// The reference's colour rules, as rules.
//
// A theme declares eleven colours and derives the rest, so this file holds
// the derivations rather than any one theme's answers. Colours stay in
// unrounded sRGB doubles until a caller finally needs the renderer's 8-bit
// colour. That last point isn't pedantry: a 6% wash stored as an alpha byte
// is really 15/255, and it lands a channel away from the reference on the
// sidebar. The same goes for a derived ink that's rounded before a hairline
// is composited from it.
//
// The searches keep the reference's iteration counts and aims. Every aim
// sits a tenth past its bar, because the result gets drawn in 8 bits.
// ---------------------------------------------------------------------------

#include <afterhours/src/drawing_helpers.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <span>

namespace theme::color {

using Color = afterhours::Color;

struct Rgb {
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
    bool operator==(const Rgb&) const = default;
};

struct Rgba {
    Rgb rgb;
    double a = 1.0;
};

inline constexpr Rgb kWhite{1.0, 1.0, 1.0};
inline constexpr Rgb kBlack{0.0, 0.0, 0.0};

inline Rgb from_color(Color c) {
    return {c.r / 255.0, c.g / 255.0, c.b / 255.0};
}

// Half away from zero at 8 bits, matching the reference's round(). A banker's
// rounding here would move a few channels by one.
inline unsigned char byte_of(double v) {
    return static_cast<unsigned char>(
        std::clamp(std::lround(v * 255.0), 0L, 255L));
}

inline Color to_color(Rgb c, double alpha = 1.0) {
    return Color{byte_of(c.r), byte_of(c.g), byte_of(c.b), byte_of(alpha)};
}

inline Color to_color(Rgba c) { return to_color(c.rgb, c.a); }

// WCAG luminance and contrast, in the reference's own definitions.
inline double linear_channel(double v) {
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

inline double luminance(Rgb c) {
    return 0.2126 * linear_channel(c.r) + 0.7152 * linear_channel(c.g) +
           0.0722 * linear_channel(c.b);
}

// The ratio itself, for searches that hold one side (or every ground)
// still while the other moves. luminance() is three pow() calls, and the
// contrast searches below used to recompute both sides -- grounds
// included -- for every candidate they tried, in every frame that drew
// metadata over a backdrop. These spellings hand the search the
// luminances it already knows; the arithmetic, and so every colour the
// searches return, is unchanged.
inline double contrast_of(double la, double lb) {
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

inline double contrast(Rgb a, Rgb b) {
    return contrast_of(luminance(a), luminance(b));
}

// `c` at opacity `o` over `surface`, per gamma-encoded sRGB channel. This is
// what the reference's contrast helpers reason about, so it's the number to
// implement against even where a compositor might put a step or two of
// difference on a display.
inline Rgb tinted(Rgb c, Rgb surface, double o) {
    return {surface.r + (c.r - surface.r) * o,
            surface.g + (c.g - surface.g) * o,
            surface.b + (c.b - surface.b) * o};
}

// The reader's contrast dial, as the channel arithmetic a contrast
// filter has always meant: each sRGB channel moves away from (or toward)
// mid grey by the factor, clamped. 1 is the identity exactly, so a reader
// who never touched the row keeps every filed byte. Hue shifts a little
// at the extremes where one channel clamps before the others -- that's
// what asking for twice the contrast of a saturated accent means, and a
// hue-preserving version would quietly give back less contrast than the
// number on the row.
inline Rgb contrasted(Rgb c, double factor) {
    if (factor == 1.0) return c;
    const auto channel = [factor](double v) {
        return std::clamp((v - 0.5) * factor + 0.5, 0.0, 1.0);
    };
    return {channel(c.r), channel(c.g), channel(c.b)};
}

inline Rgb mixed(Rgb c, Rgb toward, double a) {
    return {c.r + (toward.r - c.r) * a, c.g + (toward.g - c.g) * a,
            c.b + (toward.b - c.b) * a};
}

// Hue held, peak component scaled to `brightness`.
inline Rgb dimmed(Rgb c, double brightness) {
    const double peak = std::max({c.r, c.g, c.b});
    if (peak <= 0.0) return c;
    const double k = brightness / peak;
    return {c.r * k, c.g * k, c.b * k};
}

// The three darkness tests the reference keeps, kept apart because a
// mid-tone theme can answer them differently.
//
//   is_dark            peak-component brightness under 0.5; decides the
//                      syntax base and which way shell shading goes
//   luminance > 0.18   decides which way a contrast correction moves, and
//                      whether a pane gets the strong hover wash
//   is_light_gamma     gamma-weighted brightness over 0.5; ground opacities
inline bool is_dark(Rgb canvas) {
    return std::max({canvas.r, canvas.g, canvas.b}) < 0.5;
}

inline constexpr double kDirectionFlipLuminance = 0.18;

inline bool is_light_gamma(Rgb canvas) {
    return 0.2126 * canvas.r + 0.7152 * canvas.g + 0.0722 * canvas.b > 0.5;
}

// A colour dimmed only as far as white text needs. Untouched when white
// already clears the bar; otherwise a 24-step search over the peak component
// aiming a tenth past the bar, because the result gets drawn in 8 bits.
inline Rgb deepened(Rgb base, double bar) {
    const double white = luminance(kWhite);
    if (contrast_of(luminance(base), white) >= bar) return base;
    const double aim = bar + 0.1;
    double low = 0.0;
    double high = std::max({base.r, base.g, base.b});
    for (int i = 0; i < 24; ++i) {
        const double mid = (low + high) / 2.0;
        if (contrast_of(luminance(dimmed(base, mid)), white) >= aim)
            low = mid;
        else
            high = mid;
    }
    return dimmed(base, low);
}

namespace detail {

// Move `c` toward black or white until it clears `aim` on every ground. The
// lightest ground decides the direction, against the 0.18 luminance flip.
inline Rgb toward_contrast(Rgb c, std::span<const Rgb> grounds, double bar,
                           double aim, int iterations = 24) {
    std::array<double, 4> ground_luminance{};
    const std::size_t n = std::min(grounds.size(), ground_luminance.size());
    for (std::size_t i = 0; i < n; ++i)
        ground_luminance[i] = luminance(grounds[i]);
    const auto worst = [&](Rgb x) {
        const double lx = luminance(x);
        double out = 1e9;
        for (std::size_t i = 0; i < n; ++i)
            out = std::min(out, contrast_of(lx, ground_luminance[i]));
        for (std::size_t i = n; i < grounds.size(); ++i)
            out = std::min(out, contrast_of(lx, luminance(grounds[i])));
        return out;
    };
    if (worst(c) >= bar) return c;
    double lightest = ground_luminance[0];
    for (std::size_t i = 1; i < n; ++i)
        lightest = std::max(lightest, ground_luminance[i]);
    for (std::size_t i = n; i < grounds.size(); ++i)
        lightest = std::max(lightest, luminance(grounds[i]));
    const Rgb target =
        lightest > kDirectionFlipLuminance ? kBlack : kWhite;
    double low = 0.0;
    double high = 1.0;
    for (int i = 0; i < iterations; ++i) {
        const double mid = (low + high) / 2.0;
        if (worst(mixed(c, target, mid)) >= aim)
            high = mid;
        else
            low = mid;
    }
    return mixed(c, target, high);
}

}  // namespace detail

// Text secondary. The third ground is the one that matters: the light
// default's declared muted clears the canvas and the surface and fails only
// on the queued card, and that single ground drags the ink darker everywhere.
inline Rgb secondary_ink(Rgb muted, Rgb canvas, Rgb surface, Rgb accent) {
    const std::array<Rgb, 3> grounds{
        canvas, surface, tinted(accent, canvas, 0.12)};
    return detail::toward_contrast(muted, grounds, 4.5, 4.6);
}

// Tertiary's opacity, starting from the DECLARED muted colour at 75%. The
// reference's own comment says text secondary and its code reads the declared
// colour; in the light default those differ, so the code wins. The result is
// a translucent colour rather than a hex.
inline double tertiary_alpha(Rgb muted, Rgb canvas, Rgb surface) {
    const std::array<Rgb, 2> grounds{canvas, surface};
    const std::array<double, 2> ground_luminance{luminance(grounds[0]),
                                                 luminance(grounds[1])};
    const auto worst = [&](double o) {
        double out = 1e9;
        for (std::size_t i = 0; i < grounds.size(); ++i)
            out = std::min(out, contrast_of(luminance(tinted(muted, grounds[i], o)),
                                            ground_luminance[i]));
        return out;
    };
    if (worst(0.75) >= 3.0) return 0.75;
    double low = 0.75;
    double high = 1.0;
    for (int i = 0; i < 16; ++i) {
        const double mid = (low + high) / 2.0;
        if (worst(mid) >= 3.0)
            high = mid;
        else
            low = mid;
    }
    return std::min(1.0, std::ceil(high * 100.0) / 100.0);
}

// An ink corrected for the tint it sits on, aiming a tenth past AA.
inline Rgb ink_on_tint(Rgb c, std::span<const Rgb> surfaces,
                       double fill_opacity) {
    std::array<Rgb, 4> backgrounds{};
    const std::size_t n = std::min(surfaces.size(), backgrounds.size());
    for (std::size_t i = 0; i < n; ++i)
        backgrounds[i] = tinted(c, surfaces[i], fill_opacity);
    return detail::toward_contrast(c, std::span(backgrounds).first(n), 4.5,
                                   4.6);
}

// One ink held to the ground it actually draws on.
inline Rgb readable_ink(Rgb c, Rgb ground, double bar = 4.5) {
    const std::array<Rgb, 1> grounds{ground};
    return detail::toward_contrast(c, grounds, bar, bar + 0.1);
}

inline Rgb link_ink(Rgb accent, Rgb text_primary, Rgb canvas) {
    const Rgb quieted = mixed(accent, text_primary, 0.35);
    const std::array<Rgb, 1> grounds{canvas};
    return ink_on_tint(quieted, grounds, 0.0);
}

// The switch's off track is the secondary search with a 3:1 bar and only two
// grounds, which is why it isn't the light default's text secondary.
inline Rgb switch_off_track(Rgb muted, Rgb canvas, Rgb surface) {
    const std::array<Rgb, 2> grounds{canvas, surface};
    return detail::toward_contrast(muted, grounds, 3.0, 3.1);
}

// ---------------------------------------------------------------------------
// HSB, CIELAB, and the syntax derivation
// ---------------------------------------------------------------------------

struct Hsb {
    double h = 0.0;
    double s = 0.0;
    double b = 0.0;
};

inline Hsb hsb_of(Rgb c) {
    const double high = std::max({c.r, c.g, c.b});
    const double low = std::min({c.r, c.g, c.b});
    const double span = high - low;
    double hue = 0.0;
    if (span > 0.0) {
        if (high == c.r)
            hue = (c.g - c.b) / span / 6.0;
        else if (high == c.g)
            hue = (2.0 + (c.b - c.r) / span) / 6.0;
        else
            hue = (4.0 + (c.r - c.g) / span) / 6.0;
        if (hue < 0.0) hue += 1.0;
    }
    return {hue, high > 0.0 ? span / high : 0.0, high};
}

// The reference rebuilds a colour through a hand-written sector switch rather
// than a platform conversion, so this does too.
inline Rgb hsb_color(double hue, double sat, double bri) {
    hue -= std::floor(hue);
    sat = std::clamp(sat, 0.0, 1.0);
    bri = std::clamp(bri, 0.0, 1.0);
    const double sector = hue * 6.0;
    const int index = static_cast<int>(sector) % 6;
    const double frac = sector - std::floor(sector);
    const double p = bri * (1.0 - sat);
    const double q = bri * (1.0 - sat * frac);
    const double t = bri * (1.0 - sat * (1.0 - frac));
    const std::array<Rgb, 6> table{
        Rgb{bri, t, p}, Rgb{q, bri, p}, Rgb{p, bri, t},
        Rgb{p, q, bri}, Rgb{t, p, bri}, Rgb{bri, p, q}};
    return table[static_cast<std::size_t>(index)];
}

inline std::array<double, 3> lab_of(Rgb c) {
    const double r = linear_channel(c.r);
    const double g = linear_channel(c.g);
    const double b = linear_channel(c.b);
    const double x = (0.4124 * r + 0.3576 * g + 0.1805 * b) / 0.95047;
    const double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
    const double z = (0.0193 * r + 0.1192 * g + 0.9505 * b) / 1.08883;
    const auto f = [](double t) {
        constexpr double k = 6.0 / 29.0;
        return t > k * k * k ? std::cbrt(t) : t / (3.0 * k * k) + 4.0 / 29.0;
    };
    const double fx = f(x);
    const double fy = f(y);
    const double fz = f(z);
    return {116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz)};
}

inline double lab_distance(Rgb a, Rgb b) {
    const auto la = lab_of(a);
    const auto lb = lab_of(b);
    double sum = 0.0;
    for (std::size_t i = 0; i < 3; ++i) sum += (la[i] - lb[i]) * (la[i] - lb[i]);
    return std::sqrt(sum);
}

struct SyntaxColors {
    Rgb background;
    Rgb plain;
    Rgb keyword;
    Rgb string;
    Rgb comment;
    Rgb number;
    Rgb type;
    Rgb function;
    Rgb property;
};

namespace detail {

inline Rgb syntax_surface(Rgb canvas, Rgb elevated, bool dark, int* step_out) {
    const Hsb c = hsb_of(canvas);
    for (int step = 1; step <= 60; ++step) {
        const Rgb candidate =
            hsb_color(c.h, c.s * (dark ? 0.9 : 0.35),
                      std::max(0.0, c.b - step * 0.010));
        if (lab_distance(candidate, canvas) >= 3.2 &&
            lab_distance(candidate, elevated) >= 3.2) {
            if (step_out != nullptr) *step_out = step;
            return candidate;
        }
    }
    if (step_out != nullptr) *step_out = 0;
    return hsb_color(c.h, c.s, dark ? 0.0 : 0.85);
}

// Fit a hue to the bar. The source colour's brightness is ignored entirely:
// the search finds the dimmest brightness that still clears it, which is why
// tokens land exactly on 4.8:1 and plain exactly on 7.4:1, and why the tuned
// palettes contribute hue and saturation only.
inline Rgb syntax_fit(double hue, double sat, Rgb bg, double target,
                      bool dark) {
    const double bg_luminance = luminance(bg);
    for (int step = 0; step < 9; ++step) {
        const double s = std::max(0.0, sat - step * 0.09);
        double low = dark ? 0.20 : 0.0;
        double high = dark ? 1.0 : 0.85;
        std::optional<Rgb> best;
        for (int i = 0; i < 28; ++i) {
            const double mid = (low + high) / 2.0;
            const Rgb candidate = hsb_color(hue, s, mid);
            if (contrast_of(luminance(candidate), bg_luminance) >= target) {
                best = candidate;
                if (dark)
                    high = mid;
                else
                    low = mid;
            } else if (dark) {
                low = mid;
            } else {
                high = mid;
            }
        }
        if (best.has_value()) return *best;
    }
    return hsb_color(hue, 0.0, dark ? 1.0 : 0.0);
}

// Separation is a target rather than a guarantee: this keeps the best
// candidate it saw even when nothing reaches 20 in LAB.
inline Rgb held_apart(Rgb chosen, std::span<const Rgb> placed, double hue,
                      double sat, Rgb bg, bool dark) {
    const auto nearest = [&](Rgb c) {
        double out = 1e9;
        for (const Rgb p : placed) out = std::min(out, lab_distance(c, p));
        return out;
    };
    Rgb best = chosen;
    double best_d = nearest(chosen);
    int step = 0;
    while (best_d < 20.0 && step < 24) {
        ++step;
        for (const double sign : {1.0, -1.0}) {
            const Rgb candidate =
                syntax_fit(hue + sign * step * 0.02,
                           std::min(1.0, sat * 1.12), bg, 4.8, dark);
            const double d = nearest(candidate);
            if (d > best_d) {
                best = candidate;
                best_d = d;
            }
        }
    }
    return best;
}

}  // namespace detail

// Every theme derives its code colours from a declared base that no theme
// draws. Hues rotate by the angle between this theme's accent and the
// reference accent for its side of the light/dark line — both defaults are
// their own reference, so only the fitting moves them, and the rotation is
// what will keep one themed pane's code from looking like another's.
inline SyntaxColors derive_syntax(Rgb canvas, Rgb elevated, Rgb accent,
                                  Rgb reference_accent,
                                  const SyntaxColors& base, bool dark) {
    const double shift = hsb_of(accent).h - hsb_of(reference_accent).h;
    SyntaxColors out;
    out.background = detail::syntax_surface(canvas, elevated, dark, nullptr);

    // Placement order matters, because each token is held apart from the ones
    // already down.
    const std::array<Rgb, 7> ordered{base.keyword, base.string, base.number,
                                     base.type,    base.function,
                                     base.property, base.comment};
    std::array<Rgb, 7> placed{};
    std::size_t n = 0;
    for (const Rgb token : ordered) {
        const Hsb c = hsb_of(token);
        Rgb chosen =
            detail::syntax_fit(c.h + shift, c.s, out.background, 4.8, dark);
        if (n > 0)
            chosen = detail::held_apart(chosen, std::span(placed).first(n),
                                        c.h + shift, c.s, out.background,
                                        dark);
        placed[n++] = chosen;
    }
    out.keyword = placed[0];
    out.string = placed[1];
    out.number = placed[2];
    out.type = placed[3];
    out.function = placed[4];
    out.property = placed[5];
    out.comment = placed[6];
    const Hsb plain = hsb_of(base.plain);
    out.plain =
        detail::syntax_fit(plain.h + shift, plain.s, out.background, 7.4, dark);
    return out;
}

// ---------------------------------------------------------------------------
// Shell shading
// ---------------------------------------------------------------------------
//
// `shaded` blends in Generic RGB, because that's what the platform blend the
// reference calls does: it converts, interpolates there, and hands back a
// Generic RGB colour. Scaling sRGB components instead is visibly lighter in
// dark themes — the dark default's bed comes out #070B10 rather than #05080D.
//
// This does the conversion with the two profiles' own matrices (both in the
// D50 profile-connection space, so no adaptation step is needed between
// them) and Generic RGB's gamma, clamping to that gamut on the way in the way
// the platform does. It isn't a call into the platform, and that costs
// something: the platform's colour engine quantises the very bottom of the
// tone curve, so a channel under about 3% can come back up to 0.8/255 away
// from the exact arithmetic. Both defaults still land on the reference bytes
// for bed, bar and inactive tab, which the token tests check; a theme with a
// near-black canvas could in principle miss one channel by one. A native
// bridge would close that, at the price of the theme header needing a
// platform library to link a unit test.
namespace detail {

struct Matrix {
    std::array<std::array<double, 3>, 3> m;
};

inline Matrix columns(std::array<Rgb, 3> c) {
    Matrix out{};
    out.m = {{{c[0].r, c[1].r, c[2].r},
              {c[0].g, c[1].g, c[2].g},
              {c[0].b, c[1].b, c[2].b}}};
    return out;
}

inline Matrix inverse(Matrix a) {
    std::array<std::array<double, 6>, 3> rows{};
    for (std::size_t i = 0; i < 3; ++i) {
        for (std::size_t j = 0; j < 3; ++j) rows[i][j] = a.m[i][j];
        rows[i][3 + i] = 1.0;
    }
    for (std::size_t i = 0; i < 3; ++i) {
        const double pivot = rows[i][i];
        for (double& v : rows[i]) v /= pivot;
        for (std::size_t j = 0; j < 3; ++j) {
            if (j == i) continue;
            const double f = rows[j][i];
            for (std::size_t k = 0; k < 6; ++k) rows[j][k] -= f * rows[i][k];
        }
    }
    Matrix out{};
    for (std::size_t i = 0; i < 3; ++i)
        for (std::size_t j = 0; j < 3; ++j) out.m[i][j] = rows[i][3 + j];
    return out;
}

inline Rgb apply(const Matrix& m, Rgb v) {
    const std::array<double, 3> in{v.r, v.g, v.b};
    std::array<double, 3> out{};
    for (std::size_t i = 0; i < 3; ++i)
        for (std::size_t j = 0; j < 3; ++j) out[i] += m.m[i][j] * in[j];
    return {out[0], out[1], out[2]};
}

// sRGB and Generic RGB primaries as XYZ columns in the shared connection
// space, read from the two profiles.
inline Matrix srgb_matrix() {
    return columns({Rgb{0.4360657, 0.2224884, 0.0139160},
                    Rgb{0.3851471, 0.7168732, 0.0970764},
                    Rgb{0.1430661, 0.0606079, 0.7140962}});
}

inline Matrix generic_matrix() {
    return columns({Rgb{0.4542999267578125, 0.241912841796875,
                        0.014892578125},
                    Rgb{0.3533477783203125, 0.6736297607421875,
                        0.09063720703125},
                    Rgb{0.156646728515625, 0.0844573974609375,
                        0.719573974609375}});
}

// The profile matrices never move, so their inverses are constants of
// the program rather than a Gauss-Jordan pass inside every blend.
inline const Matrix& srgb_inverse() {
    static const Matrix m = inverse(srgb_matrix());
    return m;
}
inline const Matrix& generic_inverse() {
    static const Matrix m = inverse(generic_matrix());
    return m;
}

inline constexpr double kGenericGamma = 461.0 / 256.0;

inline double srgb_encode(double v) {
    if (v <= 0.0) return 0.0;
    return v <= 0.0031308 ? 12.92 * v
                          : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055;
}

}  // namespace detail

// Blend two sRGB colours the way the platform does: convert both to Generic
// RGB (clamped to that gamut), interpolate, convert back.
inline Rgb blended_generic(Rgb c, double fraction, Rgb other) {
    const auto to_generic = [](Rgb x) {
        const Rgb linear{linear_channel(x.r), linear_channel(x.g),
                         linear_channel(x.b)};
        const Rgb xyz = detail::apply(detail::srgb_matrix(), linear);
        const Rgb g =
            detail::apply(detail::generic_inverse(), xyz);
        const auto encode = [](double v) {
            return std::pow(std::clamp(v, 0.0, 1.0),
                            1.0 / detail::kGenericGamma);
        };
        return Rgb{encode(g.r), encode(g.g), encode(g.b)};
    };
    const Rgb mixed_g = mixed(to_generic(c), to_generic(other), fraction);
    const auto decode = [](double v) {
        return std::pow(std::clamp(v, 0.0, 1.0), detail::kGenericGamma);
    };
    const Rgb xyz = detail::apply(
        detail::generic_matrix(),
        Rgb{decode(mixed_g.r), decode(mixed_g.g), decode(mixed_g.b)});
    const Rgb linear = detail::apply(detail::srgb_inverse(), xyz);
    return {detail::srgb_encode(linear.r), detail::srgb_encode(linear.g),
            detail::srgb_encode(linear.b)};
}

inline Rgb shaded(Rgb base, double dark_fraction, double light_fraction) {
    return blended_generic(base,
                           is_dark(base) ? dark_fraction : light_fraction,
                           kBlack);
}

// Hue held, saturation softened on dark, brightness moved and clamped.
inline Rgb lifted(Rgb base, double dark_delta, double light_delta) {
    Hsb c = hsb_of(base);
    const bool dark = c.b < 0.5;
    if (dark) c.s *= 0.7;
    c.b = std::clamp(c.b + (dark ? dark_delta : -light_delta), 0.0, 1.0);
    return hsb_color(c.h, c.s, c.b);
}

// ---------------------------------------------------------------------------
// Legibility over a backdrop
// ---------------------------------------------------------------------------

// A shader bounded to a 0.40 ceiling can push the ground that far either way,
// so a fill has to clear AA over all three of these rather than over itself.
inline std::array<Rgb, 3> behinds(Rgb ground) {
    const auto scale = [&](double k, double add) {
        return Rgb{ground.r * k + add, ground.g * k + add,
                   ground.b * k + add};
    };
    return {scale(0.6, 0.4), scale(0.6, 0.0), ground};
}

inline double fill_floor(Rgb text, Rgb fill, std::span<const Rgb> behind) {
    const double text_luminance = luminance(text);
    for (int hundredth = 0; hundredth <= 100; ++hundredth) {
        const double a = hundredth / 100.0;
        bool clears = true;
        for (const Rgb b : behind)
            clears = clears &&
                     contrast_of(text_luminance, luminance(tinted(fill, b, a))) >= 4.5;
        if (clears) return a;
    }
    return 1.0;
}

inline double bubble_opacity(Rgb text, Rgb fill, Rgb ground) {
    const auto b = behinds(ground);
    return std::max(0.60, fill_floor(text, fill, b));
}

// Most of the ground table in one line: both bubbles resolve to the 0.60
// target in both defaults, so (1 + 0.6) / 2 is 0.80, and every band either
// clamps that or doesn't.
inline double strip_opacity(double bubble, double own_floor, double floor,
                            double ceiling) {
    return std::max(std::min(std::max((1.0 + bubble) / 2.0, floor), ceiling),
                    own_floor);
}

}  // namespace theme::color
