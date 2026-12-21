#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

#include "../api/types.h"
#include "../settings.h"
#include "../ui/background.h"
#include "../ui/inline_image.h"
#include "../ui/theme.h"
#include "ui_clock.h"
#include "ui_imports.h"

namespace ecs::background_pane {

namespace bg = hanabi::background;

struct State {
    int frame = 0;
    double lastTime = 0.0;
    bool lastFocus = true;
    double focusChangedAt = 0.0;
    int lastStatus = 0;
    double statusChangedAt = 0.0;
    float mouseX = 0.0f, mouseY = 0.0f;
    bool mouseSeen = false;
    float glow = 0.0f;
    unsigned long paints = 0;       // draw() calls so far
    std::size_t lastPrimitives = 0; // the last scene's quads + blobs
};

inline State& state() {
    static State s;
    return s;
}

inline bg::Rgba rgba(theme::Color c) {
    return {c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f};
}
inline theme::Color color(bg::Rgba c) {
    const auto b = [](float v) {
        return static_cast<unsigned char>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
    };
    return theme::Color{b(c.r), b(c.g), b(c.b), b(c.a)};
}

inline bg::Preset preset() { return bg::preset_from_key(Settings::get().get_background()); }

inline bg::Uniforms uniforms(const LayoutComponent::Rect& r, float mouseX, float mouseY, bool appActive,
                             bool reduceMotion, int status, bool toolActive, float streamRate,
                             float scroll, const std::string& threadId, float glowPulse) {
    State& s = state();
    const double now = hanabi::ui_clock::now_seconds();
    const double dt = s.lastTime > 0.0 ? now - s.lastTime : 0.0;
    s.lastTime = now;
    ++s.frame;
    if (appActive != s.lastFocus) {
        s.lastFocus = appActive;
        s.focusChangedAt = now;
    }
    if (status != s.lastStatus) {
        s.lastStatus = status;
        s.statusChangedAt = now;
    }
    const float px = mouseX - r.x, py = mouseY - r.y;
    const bool inside = px >= 0.0f && py >= 0.0f && px <= r.width && py <= r.height;
    if (inside) {
        if (!s.mouseSeen) {
            s.mouseX = px;
            s.mouseY = py;
            s.mouseSeen = true;
        } else {
            const float k = reduceMotion ? 1.0f : 0.18f;
            s.mouseX += (px - s.mouseX) * k;
            s.mouseY += (py - s.mouseY) * k;
        }
    }
    s.glow = glowPulse;

    bg::Uniforms u;
    u.resolution[0] = r.width;
    u.resolution[1] = r.height;
    u.time = static_cast<float>(now);
    u.time_delta = static_cast<float>(dt);
    u.frame = s.frame;
    u.mouse[0] = s.mouseX;
    u.mouse[1] = s.mouseY;
    u.mouse_inside = s.mouseSeen;
    u.scroll = scroll;
    u.pane_origin[0] = r.x;
    u.pane_origin[1] = r.y;
    u.focus = appActive;
    u.time_focus = static_cast<float>(s.focusChangedAt);
    u.reduced_motion = reduceMotion;
    u.status = status;
    u.time_status = static_cast<float>(now - s.statusChangedAt);
    u.stream_rate = streamRate;
    u.run_elapsed = status == 1 ? static_cast<float>(now - s.statusChangedAt) : 0.0f;
    u.tool_active = toolActive;
    u.background = rgba(theme::chrome::content());
    u.foreground = rgba(theme::text_primary());
    u.accent = rgba(theme::accent());
    u.highlight = rgba(theme::highlight());
    u.success = rgba(theme::success());
    u.bubble = rgba(theme::accent_surface());
    u.light = theme::mode() == theme::Mode::Light;
    u.thread_hash = bg::hash_id(threadId);
    u.glow = glowPulse;
    u.solid = bg::solid_rgba(Settings::get().get_background_color());
    u.photo = Settings::get().get_background_photo();
    return u;
}

// `clip` narrows what lands without moving the picture: a pane repaints
// its own slice of the window's photo, so the picture stays fitted to
// the window and only the visible part is drawn.
inline void draw(const RectangleType& rect, const bg::Scene& scene, theme::Color base,
                 float scrimAlpha, const RectangleType* clip = nullptr) {
    ++state().paints;
    state().lastPrimitives = bg::primitive_count(scene);
    const RectangleType visible = clip != nullptr ? *clip : rect;
    afterhours::draw_rectangle(visible, base);
    afterhours::begin_scissor_mode(static_cast<int>(visible.x), static_cast<int>(visible.y),
                                   static_cast<int>(std::ceil(visible.width)), static_cast<int>(std::ceil(visible.height)));
    {
        // The photo store's picture, fitted inside the pane and centred (never
        // upscaled past its own size: inline_image::draw's rule), under
        // everything else the scene draws and under the same scrim.
        if (!scene.photo.empty() && hanabi::inline_image::available(scene.photo)) {
            float natW = 0.0f, natH = 0.0f;
            hanabi::inline_image::natural_size(scene.photo, natW, natH);
            if (natW > 0.0f && natH > 0.0f) {
                float drawW = std::min(rect.width, natW);
                float drawH = natH * (drawW / natW);
                if (drawH > rect.height) {
                    drawH = rect.height;
                    drawW = natW * (drawH / natH);
                }
                hanabi::inline_image::draw(scene.photo,
                                           rect.x + (rect.width - drawW) * 0.5f,
                                           rect.y + (rect.height - drawH) * 0.5f,
                                           drawW, drawH);
            }
        }
        afterhours::blend_scope blend(scene.additive ? afterhours::blend::Mode::Additive
                                                     : afterhours::blend::Mode::Alpha);
        for (const bg::Quad& q : scene.quads)
            afterhours::draw_rectangle_gradient_ex(
                RectangleType{rect.x + q.x, rect.y + q.y, q.w, q.h}, color(q.tl), color(q.bl),
                color(q.tr), color(q.br));
        for (const bg::Blob& b : scene.blobs)
            afterhours::draw_circle_gradient(static_cast<int>(rect.x + b.x),
                                             static_cast<int>(rect.y + b.y), b.r, color(b.inner),
                                             color(b.outer));
    }
    afterhours::end_scissor_mode();
    theme::Color scrim = base;
    scrim.a = static_cast<unsigned char>(std::lround(std::clamp(scrimAlpha, 0.0f, 1.0f) * 255.0f));
    afterhours::draw_rectangle(visible, scrim);
}

}  // namespace ecs::background_pane
