#pragma once

// The guided permission helper for screenshot capture (ui/screen_capture.h).
//
// A refusal used to be a toast plus a bare trip to System Settings, which
// left the reader alone in a list of apps with no word on which switch or
// why. This sheet stands in for that: one step per permission the current
// settings actually need -- Screen Recording always, Accessibility only
// for app text or a modifier pair -- each naming its exact pane, opening that pane on
// its button, and reading the grant live so the step turns to Allowed while
// the reader is still looking at it.

#include <branding.h>
#include <string>

#include "../native_extras.h"
#include "../ui/inline_image.h"
#include "../ui/overlay_lifecycle.h"
#include "../ui/screen_capture.h"
#include "../ui/secondary_surface.h"
#include "components.h"
#include "ui_imports.h"

namespace ecs {

struct CaptureHelperSystem : afterhours::System<UIContext<InputAction>> {
    static constexpr float kPanelW = 560.0f;
    static constexpr float kStepH = 124.0f;

    static const char* status_words(int state) {
        return state == 1   ? "Allowed"
               : state == 2 ? "Not allowed"
               : state == 3 ? "Not asked yet"
               : state == 4 ? "Unavailable in this build"
                            : "Unknown";
    }


    // The picture flying into the draft. Drawn here because this system
    // already owns capture's sheets and runs after the composer, which
    // is what lets it aim at a thumbnail rectangle the composer just
    // laid out. Frame time rather than the wall clock: a scripted run
    // has to be able to finish an animation, and a window that wasn't
    // presented for a second shouldn't skip one either.
    void render_capture_fly(UIContext<InputAction>& ctx, AppComponent& app,
                            float dt) {
        namespace sc = hanabi::screen_capture;
        if (!app.captureFly) return;
        auto& fly = *app.captureFly;
        if (!fly.haveTarget) return;  // the composer hasn't drawn the chip yet
        if (!fly.held) fly.elapsed += dt > 0.0f ? dt : 0.0;
        const float progress = sc::fly_progress(fly.elapsed);
        if (progress >= 1.0f) {
            app.captureFly.reset();
            return;
        }
        if (!hanabi::inline_image::available(fly.path)) {
            app.captureFly.reset();
            return;
        }
        float imageW = 0.0f, imageH = 0.0f;
        hanabi::inline_image::natural_size(fly.path, imageW, imageH);
        const sc::FlyRect rect = sc::fly_rect(
            sc::fly_start(hanabi::viewport::width(), hanabi::viewport::height(),
                          imageW, imageH),
            {fly.target[0], fly.target[1], fly.target[2], fly.target[3]}, progress);
        const std::string path = fly.path;
        Entity& uiRoot = ui_imm::getUIRootEntity();
        div(ctx, mk(uiRoot, 8590),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rect.width), pixels(rect.height)})
                .with_absolute_position()
                .with_translate(rect.x, rect.y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(19)
                .with_on_draw_fg([path, rect](RectangleType) {
                    // A soft edge while it's large, none once it's a
                    // thumbnail: the shadow sells the lift, and a shadow
                    // on a 22pt chip just looks like dirt.
                    const float radius = std::min(12.0f, rect.height * 0.18f);
                    if (rect.width > 80.0f)
                        afterhours::draw_rectangle_rounded(
                            RectangleType{rect.x + 2.0f, rect.y + 8.0f, rect.width,
                                          rect.height},
                            radius / std::max(1.0f, rect.height * 0.5f), 12,
                            theme::Color{0, 0, 0, 72});
                    hanabi::inline_image::draw_rounded(path, rect.x, rect.y,
                                                       rect.width, rect.height,
                                                       radius);
                })
                .with_debug_name("capture_fly"));
    }

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float dt) override {
        namespace sc = hanabi::screen_capture;
        auto* app = find_singleton<AppComponent>();
        if (app == nullptr) return;
        render_capture_fly(ctx, *app, dt);
        if (!app->captureHelperOpen) return;
        if (app->escape == EscapeIntent::CloseCaptureHelper) {
            app->captureHelperOpen = false;
            return;
        }
        const bool textOn = Settings::get().get_capture_app_text();
        const bool pair = Settings::get().get_capture_shortcut().is_pair() &&
                          Settings::get().get_capture_hotkey_enabled();
        const auto needed = sc::capture_permissions_needed(textOn, pair);
        const float panelH = 150.0f + kStepH * static_cast<float>(needed.size()) +
                             12.0f * static_cast<float>(needed.size());
        Entity& uiRoot = ui_imm::getUIRootEntity();
        const auto rect = hanabi::surface::centered(hanabi::viewport::width(),
                                                    hanabi::viewport::height(), kPanelW, panelH);
        const float w = rect.width - hanabi::surface::kSheetPadH * 2.0f;
        // Above the settings search field's own layer (11), or it floats
        // over the scrim.
        auto backdrop = button(ctx, mk(uiRoot, 8600),
            hanabi::surface::scrim(hanabi::viewport::width(), hanabi::viewport::height(), 12)
                .with_debug_name("capture_helper_backdrop"));
        if (hanabi::overlay::dismisses(static_cast<bool>(backdrop), ctx.mouse.pos.x,
                                       ctx.mouse.pos.y, rect)) {
            app->captureHelperOpen = false;
            return;
        }
        auto panel = div(ctx, mk(uiRoot, 8610),
                         hanabi::surface::sheet(rect, 13).with_debug_name("capture_helper_panel"));
        div(ctx, mk(panel.ent(), 1),
            ComponentConfig{}
                .with_label("Set up screenshot capture")
                .with_size(ComponentSize{pixels(w), pixels(30)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::H1)
                .with_alignment(TextAlignment::Left)
                .with_render_layer(13)
                .with_debug_name("capture_helper_title"));
        div(ctx, mk(panel.ent(), 2),
            ComponentConfig{}
                .with_label(needed.size() > 1
                                ? "Capture needs these switches with the current settings."
                                : "The picture needs one switch. Nothing here needs "
                                  "Accessibility.")
                .with_size(ComponentSize{pixels(w), pixels(22)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_render_layer(13)
                .with_debug_name("capture_helper_intro"));

        int id = 10;
        int step = 0;
        for (const auto permission : needed) {
            ++step;
            const bool screen = permission == sc::CapturePermission::ScreenRecording;
            const int state = screen ? native_permission_screen_recording()
                                     : native_permission_accessibility();
            const std::string key = screen ? "screen" : "accessibility";
            auto card = div(ctx, mk(panel.ent(), id++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(w), pixels(kStepH)})
                    .with_margin(Margin{.top = pixels(12)})
                    .with_padding(Padding{.top = pixels(12), .left = pixels(14),
                                          .bottom = pixels(12), .right = pixels(14)})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_custom_background(theme::panel_bg_2())
                    .with_border(theme::hairline_on(theme::panel_bg_2()), pixels(1.0f))
                    .with_corner_radius(hanabi::surface::kControlCorner)
                    .with_render_layer(13)
                    .with_debug_name("capture_helper_step_" + key));
            const float inner = w - 28.0f;
            auto head = div(ctx, mk(card.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(inner), pixels(24)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(13)
                    .with_debug_name("capture_helper_head_" + key));
            div(ctx, mk(head.ent(), 1),
                ComponentConfig{}
                    .with_label(std::to_string(step) + ". " + sc::capture_permission_name(permission))
                    .with_size(ComponentSize{pixels(inner - 170.0f), pixels(24)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_render_layer(13)
                    .with_debug_name("capture_helper_name_" + key));
            div(ctx, mk(head.ent(), 2),
                ComponentConfig{}
                    .with_label(status_words(state))
                    .with_size(ComponentSize{pixels(170), pixels(24)})
                    .with_transparent_bg()
                    .with_custom_text_color(state == 1 ? theme::accent() : theme::ask_caveat_ink())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Right)
                    .with_render_layer(13)
                    .with_debug_name("capture_helper_status_" + key));
            div(ctx, mk(card.ent(), 2),
                ComponentConfig{}
                    .with_label(sc::capture_permission_why(permission, textOn, pair))
                    .with_size(ComponentSize{pixels(inner), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_render_layer(13)
                    .with_debug_name("capture_helper_why_" + key));
            // The exact pane, spelled the way System Settings spells it, so
            // the button's destination can be checked before it's pressed.
            div(ctx, mk(card.ent(), 3),
                ComponentConfig{}
                    .with_label(sc::capture_permission_pane(permission))
                    .with_size(ComponentSize{pixels(inner), pixels(20)})
                    .with_margin(Margin{.top = pixels(2)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_render_layer(13)
                    .with_debug_name("capture_helper_pane_" + key));
            auto foot = div(ctx, mk(card.ent(), 4),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(inner), pixels(30)})
                    .with_margin(Margin{.top = pixels(6)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(13)
                    .with_debug_name("capture_helper_foot_" + key));
            div(ctx, mk(foot.ent(), 1),
                ComponentConfig{}
                    .with_label(state == 1 ? std::string("All set.")
                                           : "Turn on " + std::string(product_branding::kAppName) +
                                                 " in the list.")
                    .with_size(ComponentSize{pixels(inner - 210.0f), pixels(22)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_render_layer(13)
                    .with_debug_name("capture_helper_move_" + key));
            if (state != 1 && state != 4 &&
                button(ctx, mk(foot.ent(), 2),
                       ComponentConfig{}
                           .with_label(std::string("Open ") + sc::capture_permission_name(permission))
                           .with_size(ComponentSize{pixels(210), pixels(28)})
                           .with_custom_background(theme::accent())
                           .with_custom_text_color(theme::Color{255, 255, 255, 255})
                           .with_font_size(theme::type::SM)
                           .with_alignment(TextAlignment::Center)
                           .with_corner_radius(6.0f)
                           .with_cursor(afterhours::ui::CursorType::Pointer)
                           .with_render_layer(13)
                           .with_debug_name("capture_helper_open_" + key))) {
                if (screen) native_open_screen_recording_settings();
                else native_open_accessibility_settings();
            }
        }

        div(ctx, mk(panel.ent(), id++),
            ComponentConfig{}
                .with_label("The steps read the switches live.")
                .with_size(ComponentSize{pixels(w), pixels(20)})
                .with_margin(Margin{.top = pixels(12)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_render_layer(13)
                .with_debug_name("capture_helper_live"));
        auto actions = div(ctx, mk(panel.ent(), id++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(34)})
                .with_margin(Margin{.top = pixels(6)})
                .with_flex_direction(FlexDirection::Row)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(13)
                .with_debug_name("capture_helper_actions"));
        if (button(ctx, mk(actions.ent(), 1),
                   ComponentConfig{}
                       .with_label("Done")
                       .with_size(ComponentSize{pixels(90), pixels(28)})
                       .with_transparent_bg()
                       .with_border(theme::border_raised(), pixels(1.0f))
                       .with_custom_text_color(theme::text_primary())
                       .with_font_size(theme::type::SM)
                       .with_corner_radius(6.0f)
                       .with_cursor(afterhours::ui::CursorType::Pointer)
                       .with_render_layer(13)
                       .with_debug_name("capture_helper_done")))
            app->captureHelperOpen = false;
    }
};

}  // namespace ecs
