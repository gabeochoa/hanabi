#pragma once

// The window bed, and the shapes that stand on it.
//
// One backdrop runs unbroken in window coordinates through the outer
// frame, the gutters and the pane bodies. The frame and gutters wear the
// bed colour at 30% over it; a pane body shows it plain; the sidebar sits
// over it at its derived ground opacity, and the tab rail and composer
// are solid, so nothing there moves. With the backdrop off the bed is
// flat and exact, which is the arm the probes check.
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
#include <future>
#include <string>
#include <vector>

#include "../settings.h"
#include "../ui/background.h"
#include "../ui/decode_to_fit.h"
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

namespace detail {

struct SmokePixels {
    std::string key;
    int w = 0, h = 0;
    std::vector<unsigned char> pixels;
};

struct SmokeTexture {
    TextureType tex{};
    int w = 0, h = 0;
    std::string key;
    // The texture this frame is drawing, decided once. Every draw in a
    // frame reads the same one, however the clock or the size moves
    // while the frame is being built.
    std::uint32_t frame = 0;
    bool frame_decided = false;
    // Replaced last frame; destroyed on a later frame, never while a
    // draw queued against it might still be waiting for the flush.
    TextureType retired{};
    std::future<SmokePixels> pending;
    float last_win_w = 0.0f, last_win_h = 0.0f;
    double size_changed_at = -1.0;
};

inline SmokeTexture& smoke_texture() {
    static SmokeTexture t;
    return t;
}

// What the cached texture holds: the smoke field, or one of the older
// presets' scenes sampled per pixel (ui/background.h says why the scene
// can't draw as immediate primitives any more).
struct FieldSpec {
    hanabi::background::Preset preset = hanabi::background::Preset::Smoke;
    hanabi::smoke::Palette palette{};
    hanabi::background::Scene scene;
    hanabi::background::Rgba base{};
    float scrim = 0.0f;
};

inline SmokePixels make_smoke_pixels(std::string key, float winW, float winH,
                                     FieldSpec spec,
                                     double step, std::uint32_t hash) {
    SmokePixels out;
    out.key = std::move(key);
    out.w = std::max(8, static_cast<int>(winW / 3.0f));
    out.h = std::max(8, static_cast<int>(winH / 3.0f));
    out.pixels.resize(static_cast<std::size_t>(out.w) * out.h * 4);
    for (int y = 0; y < out.h; ++y)
        for (int x = 0; x < out.w; ++x) {
            const double wx = (x + 0.5) * winW / out.w;
            const double wy = (y + 0.5) * winH / out.h;
            theme::Color px;
            if (spec.preset == hanabi::background::Preset::Smoke) {
                px = theme::color::to_color(hanabi::smoke::field(
                    wx, wy, winH, spec.palette, step, hash));
            } else {
                const auto c = hanabi::background::sample_scene(
                    spec.scene, static_cast<float>(wx),
                    static_cast<float>(wy), spec.base, spec.scrim);
                const auto byte = [](float v) {
                    return static_cast<unsigned char>(
                        std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
                };
                px = theme::Color{byte(c.r), byte(c.g), byte(c.b), 255};
            }
            const std::size_t at =
                (static_cast<std::size_t>(y) * out.w + x) * 4;
            out.pixels[at] = px.r;
            out.pixels[at + 1] = px.g;
            out.pixels[at + 2] = px.b;
            out.pixels[at + 3] = 255;
        }
    return out;
}

inline void install_smoke(SmokeTexture& cache, SmokePixels made) {
    const hanabi::AutoreleaseFrame pool;
    TextureType tex = afterhours::metal_texture_detail::load_texture_from_pixels(
        made.pixels.data(), made.w, made.h);
    hanabi::decode_to_fit::detail::reject_if_unsamplable(tex);
    if (tex.img_id == 0) return;
    if (cache.retired.img_id != 0) afterhours::unload_texture(cache.retired);
    cache.retired = cache.tex;
    cache.tex = tex;
    cache.w = made.w;
    cache.h = made.h;
    cache.key = std::move(made.key);
}

// The smoke at a third of window size, cached. It moves slowly enough
// that a new texture every half second is motion and not a slideshow,
// and the capture clock pins it outright in a fixture.
//
// Three rules keep it from eating frames, or the process:
//
//   One texture per frame. The decision happens on the frame's first
//   draw and every later draw reuses it. Regenerating mid-frame -- the
//   half-second step crossing while corners were still being cut --
//   destroyed the texture the bed had already queued, and sokol
//   aborted the whole app at the flush ("view no longer alive",
//   measured on the first frame and inside almost every resize).
//
//   No new texture while the size is moving. The existing one
//   stretches over the new window (draw_field samples by fraction, so
//   it stays unbroken), and a fresh one is asked for once the size has
//   held still for a beat. Keying the cache on the exact size used to
//   re-evaluate the whole CPU field for every pixel of a drag: about
//   14 ms of a 16 ms live-resize frame.
//
//   The field is evaluated off the frame thread. A windowed frame only
//   ever uploads pixels that are already made; it draws the old smoke
//   while the next one cooks. The first texture and every headless
//   capture stay synchronous, because neither has an old texture to
//   draw or a later frame to catch up in. The click sweep is the one
//   headless run that takes the windowed path: it has later frames, and
//   charging a tab switch for a synchronous field the real app cooks
//   off-thread would measure the harness, not the click.
inline TextureType* smoke(float winW, float winH) {
#if defined(AFTER_HOURS_USE_METAL)
    SmokeTexture& cache = smoke_texture();
    const std::uint32_t frame =
        afterhours::graphics::metal_detail::g_frame_index;
    if (cache.frame_decided && cache.frame == frame)
        return cache.tex.img_id != 0 ? &cache.tex : nullptr;
    cache.frame = frame;
    cache.frame_decided = true;
    if (cache.retired.img_id != 0) {
        const hanabi::AutoreleaseFrame pool;
        afterhours::unload_texture(cache.retired);
        cache.retired = TextureType{};
    }

    const double now = hanabi::ui_clock::now_seconds();
    if (cache.pending.valid() &&
        cache.pending.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        install_smoke(cache, cache.pending.get());
        hanabi::prof::tick("smoke.installed");
    }
    if (winW != cache.last_win_w || winH != cache.last_win_h) {
        cache.last_win_w = winW;
        cache.last_win_h = winH;
        cache.size_changed_at = now;
    }

    const double step = hanabi::ui_clock::reduce_motion()
                            ? 0.0
                            : std::floor(now * 2.0) / 2.0;
    const theme::Color canvas = theme::canvas();
    const theme::Color accent = theme::accent();
    const std::string key = std::to_string(static_cast<int>(winW)) + "x" +
                            std::to_string(static_cast<int>(winH)) + ":" +
                            std::to_string(canvas.r) + "," +
                            std::to_string(canvas.g) + "," +
                            std::to_string(canvas.b) + ":" +
                            std::to_string(accent.r) + "," +
                            std::to_string(accent.g) + ":" + thread_id() +
                            ":" + std::to_string(step) + ":" +
                            (theme::is_dark() ? "d" : "l") + ":" +
                            Settings::get().get_background() + ":" +
                            Settings::get().get_background_dim() + ":" +
                            Settings::get().get_background_color();
    if (cache.key == key && cache.tex.img_id != 0) return &cache.tex;

    const auto& ro = theme::roles();
    FieldSpec spec;
    spec.preset = preset();
    spec.palette = {ro.canvas, ro.stripe, ro.tab_ink, ro.stamp,
                    theme::is_dark()};
    if (spec.preset != hanabi::background::Preset::Smoke) {
        auto u = background_pane::uniforms(
            LayoutComponent::Rect{0.0f, 0.0f, winW, winH}, -1.0f, -1.0f,
            true, hanabi::ui_clock::reduce_motion(), 0, false, 0.0f, 0.0f,
            thread_id(), 0.0f);
        u.time = static_cast<float>(step);
        spec.scene = hanabi::background::scene_for(spec.preset, u);
        spec.base = background_pane::rgba(theme::canvas());
        spec.scrim = hanabi::background::scrim_alpha(
            hanabi::background::dim_from_key(
                Settings::get().get_background_dim()));
        ++background_pane::state().paints;
        background_pane::state().lastPrimitives =
            hanabi::background::primitive_count(spec.scene);
    }
    const FieldSpec palette = spec;
    const std::uint32_t hash = hanabi::background::hash_id(thread_id());
    if (cache.tex.img_id == 0 ||
        (hanabi::ui_clock::headless_run() && !hanabi::click_sweep::enabled())) {
        hanabi::prof::tick("smoke.sync_regen");
        install_smoke(cache,
                      make_smoke_pixels(key, winW, winH, palette, step, hash));
        return cache.tex.img_id != 0 ? &cache.tex : nullptr;
    }
    // Still moving, or already cooking exactly this: stretch the old one.
    constexpr double kSizeSettleSeconds = 0.15;
    if (now - cache.size_changed_at < kSizeSettleSeconds)
        return &cache.tex;
    if (cache.pending.valid()) return &cache.tex;
    hanabi::prof::tick("smoke.async_regen");
    cache.pending = std::async(std::launch::async, [key, winW, winH, palette,
                                                    step, hash] {
        return make_smoke_pixels(key, winW, winH, palette, step, hash);
    });
    return &cache.tex;
#else
    (void)winW;
    (void)winH;
    return nullptr;
#endif
}

}  // namespace detail

// The backdrop inside `rect`, sampled in window coordinates so two panes
// never show a seam where the field restarted. Every preset but a photo
// comes through the one cached texture; a photo draws once as the bed
// and the panes stand transparent over it, so its cards keep square
// corner squares where the cut would need the picture back.
inline void draw_field(RectangleType rect) {
    const float winW = hanabi::viewport::width();
    const float winH = hanabi::viewport::height();
    if (!backdrop_on()) {
        afterhours::draw_rectangle(rect, theme::canvas());
        return;
    }
    if (preset() == hanabi::background::Preset::Photo) {
        if (rect.width >= winW && rect.height >= winH) {
            const auto u = background_pane::uniforms(
                LayoutComponent::Rect{0.0f, 0.0f, winW, winH}, -1.0f, -1.0f,
                true, hanabi::ui_clock::reduce_motion(), 0, false, 0.0f,
                0.0f, thread_id(), 0.0f);
            background_pane::draw(
                RectangleType{0.0f, 0.0f, winW, winH},
                hanabi::background::scene_for(preset(), u), theme::canvas(),
                hanabi::background::scrim_alpha(
                    hanabi::background::dim_from_key(
                        Settings::get().get_background_dim())));
        }
        return;
    }
    if (TextureType* tex = detail::smoke(winW, winH)) {
        const auto& cache = detail::smoke_texture();
        const RectangleType src{rect.x / winW * cache.w,
                                rect.y / winH * cache.h,
                                rect.width / winW * cache.w,
                                rect.height / winH * cache.h};
        afterhours::draw_texture_pro(*tex, src, rect,
                                     Vector2Type{0.0f, 0.0f}, 0.0f,
                                     theme::Color{255, 255, 255, 255});
        if (smoke_on()) {
            theme::Color veil = theme::chrome::bed();
            veil.a = static_cast<unsigned char>(std::lround(0.30 * 255.0));
            afterhours::draw_rectangle(rect, veil);
        }
        return;
    }
    afterhours::draw_rectangle(rect, theme::canvas());
}

inline theme::Color veil_color() {
    theme::Color c = theme::chrome::bed();
    c.a = static_cast<unsigned char>(std::lround(0.30 * 255.0));
    return c;
}

// Frame and gutters: the field under the bed at 30%. Flat with no backdrop.
inline void draw_bed(RectangleType rect) {
    if (!backdrop_on()) {
        afterhours::draw_rectangle(rect, theme::chrome::bed());
        return;
    }
    draw_field(rect);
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

// One outline on the focused panel, in its own stripe, at the silhouette's
// radius. Drawn as four edges and four arcs' worth of short strokes,
// because a rounded-lines primitive takes a roundness fraction this
// renderer quantises badly at 13 on a tall card.
inline void draw_focus_ring(RectangleType r, float radius) {
    const float width = theme::stroke::pane_focus_width();
    // The pane stripe, not the authored accent slot.
    theme::Color ink = theme::color::to_color(theme::roles().stripe);
    ink.a = static_cast<unsigned char>(
        std::lround(theme::stroke::pane_focus_opacity() * 255.0));
    const float inset = width * 0.5f;
    const RectangleType q{r.x + inset, r.y + inset, r.width - width,
                          r.height - width};
    // Straight runs.
    afterhours::draw_rectangle(
        RectangleType{q.x + radius, r.y, q.width - 2 * radius, width}, ink);
    afterhours::draw_rectangle(RectangleType{q.x + radius, r.y + r.height - width,
                                             q.width - 2 * radius, width},
                               ink);
    afterhours::draw_rectangle(
        RectangleType{r.x, q.y + radius, width, q.height - 2 * radius}, ink);
    afterhours::draw_rectangle(RectangleType{r.x + r.width - width, q.y + radius,
                                             width, q.height - 2 * radius},
                               ink);
    // Corners, a point every few degrees at the ring's own width.
    for (int corner = 0; corner < 4; ++corner) {
        const bool right = corner == 1 || corner == 2;
        const bool bottom = corner >= 2;
        const float cx = right ? r.x + r.width - radius : r.x + radius;
        const float cy = bottom ? r.y + r.height - radius : r.y + radius;
        for (int i = 0; i <= 10; ++i) {
            const double a = (static_cast<double>(i) / 10.0) * 1.5707963;
            const float dx = static_cast<float>(std::cos(a)) * (radius - inset);
            const float dy = static_cast<float>(std::sin(a)) * (radius - inset);
            const float x = cx + (right ? dx : -dx);
            const float y = cy + (bottom ? dy : -dy);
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
