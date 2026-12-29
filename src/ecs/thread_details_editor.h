#pragma once

// Arranging the thread details rows, in one control for both places
// that offer it: the popover's own Arrange state, and Settings. The
// rules themselves -- what a drag lands on, how a file normalises --
// are pure and live in ui/thread_details.h; this draws them.
//
// Every row in the catalog draws here, including ones this thread has
// nothing to say about. Hiding Cache on a thread that reported no
// cache is a perfectly good choice about the next thread, and an
// editor that only listed today's rows couldn't take it.

#include <algorithm>
#include <string>

#include "../ui/act_on_press.h"
#include "../ui/accessibility.h"
#include "../ui/thread_details.h"
#include "ui_imports.h"

namespace ecs {

inline constexpr float kThreadDetailArrangeRowH = 26.0f;

inline float thread_detail_arranger_h() {
    return kThreadDetailArrangeRowH *
           static_cast<float>(hanabi::thread_details::kRows.size());
}

// `panelId` names a popover panel to keep focus on after a press, or
// -1 in Settings, where focus belongs to the control pressed. A press
// inside an imm popover leaves focus at the root by the end of the
// frame and the next frame dismisses the panel (the context popover's
// Details row measured the same thing), so the popover passes its
// panel and every press here hands focus back to it.
inline void render_thread_detail_arranger(UIContext<InputAction>& ctx,
                                          Entity& parent, AppComponent& app,
                                          float width, int keyBase,
                                          const std::string& prefix,
                                          theme::Color ground,
                                          long long panelId = -1) {
    namespace td = hanabi::thread_details;
    // The release commits. Until then the preview is drawn from the
    // arrangement the press started with, so dragging back to where
    // you started puts the row back exactly, and Settings isn't
    // written once a frame for a gesture that hasn't landed.
    if (app.threadDetailsDrag.live && !ctx.mouse.left_down) {
        Settings::get().set_thread_detail_rows(td::drag_preview(
            app.threadDetailsDrag.original, app.threadDetailsDrag.row,
            ctx.mouse.pos.y - app.threadDetailsDrag.startY,
            kThreadDetailArrangeRowH));
        app.threadDetailsDrag.live = false;
    }
    const td::Arrangement shown =
        app.threadDetailsDrag.live
            ? td::drag_preview(app.threadDetailsDrag.original,
                               app.threadDetailsDrag.row,
                               ctx.mouse.pos.y - app.threadDetailsDrag.startY,
                               kThreadDetailArrangeRowH)
            : Settings::get().get_thread_detail_rows();

    constexpr float kHandleW = 24.0f;
    constexpr float kStepW = 22.0f;
    constexpr float kToggleW = 52.0f;
    const float labelW =
        std::max(40.0f, width - kHandleW - kStepW * 2.0f - kToggleW);
    int key = keyBase;
    for (const td::Choice& choice : shown) {
        const td::Definition& def = td::definition(choice.row);
        const std::string id(def.id);
        const bool dragging = app.threadDetailsDrag.live &&
                              app.threadDetailsDrag.row == choice.row;
        auto row = div(ctx, mk(parent, key++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(width),
                                         pixels(kThreadDetailArrangeRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                // The dragged row wears the hover fill for the whole
                // gesture: the pointer may be rows away from it by
                // now, and it's still the thing being carried.
                .with_custom_background(
                    dragging ? theme::hover_over(ground) : ground)
                .with_corner_radius(6.0f)
                .with_debug_name(prefix + id));
        const auto pressable = [&](auto& btn) {
            btn.ent().template addComponentIfMissing<afterhours::ui::InFocusCluster>();
            btn.ent().template removeComponentIfExists<afterhours::ui::SkipWhenTabbing>();
        };
        const auto hold_focus = [&ctx, panelId] {
            if (panelId >= 0)
                ctx.set_focus(static_cast<afterhours::EntityID>(panelId));
        };

        auto handle = button(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kHandleW),
                                         pixels(kThreadDetailArrangeRowH)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(ground))
                .with_corner_radius(6.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_on_draw_fg([dragging](RectangleType r) {
                    const theme::Color ink =
                        dragging ? theme::accent() : theme::text_faint();
                    const float cx = r.x + r.width * 0.5f;
                    const float cy = r.y + r.height * 0.5f;
                    for (float dy : {-4.0f, 0.0f, 4.0f})
                        for (float dx : {-2.5f, 2.5f})
                            afterhours::draw_circle_v({cx + dx, cy + dy},
                                                      1.2f, ink);
                })
                .with_debug_name(prefix + "drag_" + id));
        pressable(handle);
        hanabi::a11y::describe(
            handle.ent(),
            {.value = "Drag " + std::string(def.label),
             .role = hanabi::a11y::Role::Button});
        hanabi::ui::act_on_press(handle, [&app, &ctx, hold_focus,
                                          rowId = choice.row] {
            app.threadDetailsDrag = {true, rowId, ctx.mouse.pos.y,
                                     Settings::get().get_thread_detail_rows()};
            hold_focus();
        });

        auto label = div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(std::string(def.label))
                .with_size(ComponentSize{pixels(labelW),
                                         pixels(kThreadDetailArrangeRowH)})
                .with_text_inset(2.0f, 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(choice.shown ? theme::text_primary()
                                                     : theme::text_faint())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(prefix + "label_" + id));
        hanabi::a11y::set_name(
            label.ent(), std::string(def.label) + (choice.shown ? "" : ", hidden"));

        // The keyboard's way to the same move. A drag handle alone
        // would make the order a pointer-only choice, and the screen
        // reader gets these by name.
        for (int side = 0; side < 2; ++side) {
            const int delta = side == 0 ? -1 : 1;
            auto stepBtn = button(ctx, mk(row.ent(), 3 + side),
                ComponentConfig{}
                    .with_label(side == 0 ? "\xe2\x86\x91" : "\xe2\x86\x93")
                    .with_size(ComponentSize{pixels(kStepW),
                                             pixels(kThreadDetailArrangeRowH)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(ground))
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Center)
                    .with_corner_radius(6.0f)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_debug_name(prefix + (side == 0 ? "up_" : "down_") + id));
            pressable(stepBtn);
            hanabi::a11y::describe(
                stepBtn.ent(),
                {.value = "Move " + std::string(def.label) +
                          (side == 0 ? " up" : " down"),
                 .role = hanabi::a11y::Role::Button});
            hanabi::ui::act_on_press(stepBtn, [hold_focus, delta,
                                               rowId = choice.row] {
                Settings::get().set_thread_detail_rows(td::step(
                    Settings::get().get_thread_detail_rows(), rowId, delta));
                hold_focus();
            });
        }

        auto toggle = button(ctx, mk(row.ent(), 5),
            ComponentConfig{}
                .with_label(choice.shown ? "Hide" : "Show")
                .with_size(ComponentSize{pixels(kToggleW),
                                         pixels(kThreadDetailArrangeRowH)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(ground))
                .with_custom_text_color(choice.shown ? theme::text_secondary()
                                                     : theme::accent())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Center)
                .with_corner_radius(6.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_debug_name(prefix + "toggle_" + id));
        pressable(toggle);
        hanabi::a11y::describe(
            toggle.ent(),
            {.value = std::string(choice.shown ? "Hide " : "Show ") +
                      std::string(def.label),
             .role = hanabi::a11y::Role::Button});
        hanabi::ui::act_on_press(toggle, [hold_focus, rowId = choice.row] {
            Settings::get().set_thread_detail_rows(
                td::toggle(Settings::get().get_thread_detail_rows(), rowId));
            hold_focus();
        });
    }
}

}  // namespace ecs
