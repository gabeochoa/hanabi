#pragma once

// Help > Triage an Issue: the step before a bug report, where the app
// reads its own logs and drafts the investigation instead of asking the
// reader to describe a freeze from memory.
//
// The sheet asks what happened, shows which logs Hanabi found and the
// scrubbed lines that matter most, and then stops. Its one action puts a
// composed draft in a new thread's composer, unsent: the draft tells the
// agent to investigate only and to ask before fixing, filing or posting
// anything, and sending it is still the reader's press. There's no door
// here that files an issue, on purpose -- Report a Bug is that door, and
// triage is what you do before you know whether it's worth opening.
//
// Logs are collected once, as the sheet opens, so the preview and the
// draft can't disagree about what was in them.

#include <string>
#include <vector>

#include "../triage.h"
#include "../ui/field_caret.h"
#include "../ui/field_chrome.h"
#include "../ui/overlay_lifecycle.h"
#include "../ui/secondary_surface.h"
#include "components.h"
#include "keyboard_focus.h"
#include "text_edit_actions.h"
#include "ui_imports.h"

namespace ecs {

struct TriageSystem : afterhours::System<UIContext<InputAction>> {
    static constexpr float kPanelW = 700.0f;
    static constexpr float kPanelH = 540.0f;

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        if (app == nullptr) return;
        if (!app->showTriage) {
            collected_ = false;
            return;
        }
        if (app->escape == EscapeIntent::CloseTriage) {
            app->showTriage = false;
            collected_ = false;
            return;
        }
        if (!collected_) {
            collected_ = true;
            logs_ = hanabi::triage::collect(hanabi::triage::state_dir(),
                                            hanabi::triage::home_dir());
        }

        ctx.theme.background = theme::panel_bg();
        Entity& uiRoot = ui_imm::getUIRootEntity();
        const auto rect = hanabi::surface::centered(
            hanabi::viewport::width(), hanabi::viewport::height(), kPanelW,
            kPanelH);
        const float w = rect.width - hanabi::surface::kSheetPadH * 2.0f;
        auto backdrop = button(
            ctx, mk(uiRoot, 8420),
            hanabi::surface::scrim(hanabi::viewport::width(),
                                   hanabi::viewport::height(), 10)
                .with_debug_name("triage_backdrop"));
        if (hanabi::overlay::dismisses(static_cast<bool>(backdrop),
                                       ctx.mouse.pos.x, ctx.mouse.pos.y,
                                       rect)) {
            app->showTriage = false;
            collected_ = false;
            return;
        }
        auto panel = div(ctx, mk(uiRoot, 8430),
                         hanabi::surface::sheet(rect, 11)
                             .with_debug_name("triage_panel"));

        const auto text = [&](Entity& at, int id, const std::string& words,
                              float h, theme::Color ink, float size,
                              const std::string& dbg) {
            div(ctx, mk(at, id),
                ComponentConfig{}
                    .with_label(words)
                    .with_size(ComponentSize{pixels(w), pixels(h)})
                    .with_transparent_bg()
                    .with_custom_text_color(ink)
                    .with_font_size(size)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_render_layer(11)
                    .with_debug_name(dbg));
        };
        text(panel.ent(), 1, "Triage an issue", 30.0f, theme::text_primary(),
             theme::type::H1, "triage_title");
        text(panel.ent(), 2,
             "Hanabi reads its own logs first, then drafts a thread you can "
             "review.",
             20.0f, theme::text_secondary(), theme::type::SM, "triage_hint");
        text(panel.ent(), 3, "What happened?", 22.0f, theme::text_primary(),
             theme::type::SM, "triage_what_label");

        auto box = div(
            ctx, mk(panel.ent(), 4),
            hanabi::surface::field(w, 11)
                .with_size(ComponentSize{pixels(w), pixels(84)})
                .with_border(theme::border_raised(), pixels(1.0f))
                .with_custom_background(theme::panel_bg())
                .with_padding(Padding{.top = pixels(6),
                                      .right = pixels(8),
                                      .bottom = pixels(6),
                                      .left = pixels(8)})
                .with_render_layer(11)
                .with_debug_name("triage_text_wrap"));
        auto triageEp = mk(box.ent(), 1);
        if (triageEp.first.get().has<afterhours::text_input::HasTextAreaState>())
            edit_actions::apply_pending(
                static_cast<int>(triageEp.first.get().id),
                triageEp.first.get()
                    .get<afterhours::text_input::HasTextAreaState>(),
                app->triageText, edit_actions::app_clipboard());
        auto field = afterhours::ui::imm::text_area(
            ctx, triageEp, app->triageText,
            ComponentConfig{}
                .with_line_height(pixels(18.0f))
                .with_max_lines(40)
                .with_submit_on_enter(false)
                .with_size(ComponentSize{percent(1.0f), percent(1.0f)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_render_layer(11)
                .with_debug_name("triage_text"));
        hanabi::ui::field_caret::align_text_area(field.ent(), ctx.theme);
        hanabi::ui::field_chrome::clear_forced_fill(
            focusable_field(field.ent()));
        hanabi::ui::field_chrome::clear_focus_border(
            focusable_field(field.ent()));
        if (app->triageFocusFrames > 0) {
            --app->triageFocusFrames;
            ctx.set_focus(focusable_field(field.ent()));
        }

        std::string found;
        for (const auto& f : logs_.files)
            found += (found.empty() ? "" : "  \xc2\xb7  ") +
                     hanabi::triage::summary_of(f);
        text(panel.ent(), 5, "Logs Hanabi collected", 24.0f,
             theme::text_primary(), theme::type::SM, "triage_logs_label");
        text(panel.ent(), 6, found, 20.0f, theme::text_secondary(),
             theme::type::SM, "triage_logs_found");
        text(panel.ent(), 7,
             "Scrubbed before anything is drafted: home paths, tokens and "
             "addresses are gone.",
             20.0f, theme::text_secondary(), theme::type::SM,
             "triage_scrub_note");

        const std::vector<std::string> preview =
            hanabi::triage::preview_lines(logs_);
        auto logBox = div(
            ctx, mk(panel.ent(), 8),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(176)})
                .with_margin(Margin{.top = pixels(6)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::border_raised(), pixels(1.0f))
                .with_padding(Padding{.top = pixels(8),
                                      .right = pixels(10),
                                      .bottom = pixels(8),
                                      .left = pixels(10)})
                .with_corner_radius(6.0f)
                .with_render_layer(11)
                .with_debug_name("triage_log_box"));
        if (preview.empty())
            div(ctx, mk(logBox.ent(), 1),
                ComponentConfig{}
                    .with_label("No log lines yet. The draft will say so "
                                "rather than inventing any.")
                    .with_size(ComponentSize{pixels(w - 20), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_render_layer(11)
                    .with_debug_name("triage_log_empty"));
        int id = 1;
        for (const auto& line : preview) {
            div(ctx, mk(logBox.ent(), id),
                ComponentConfig{}
                    .with_label(line)
                    .with_size(ComponentSize{pixels(w - 20), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font("mono", theme::type::code_chrome_points(
                                           theme::type::CAPTION_PT))
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_render_layer(11)
                    .with_debug_name("triage_log_" +
                                     std::to_string(id - 1)));
            ++id;
        }

        // The ask, in the sheet rather than buried in a draft somebody
        // might send without reading to the end of it.
        text(panel.ent(), 30,
             "The draft asks the agent to investigate only, and to ask you "
             "before fixing,",
             22.0f, theme::text_primary(), theme::type::SM, "triage_ask_0");
        text(panel.ent(), 31,
             "filing or posting anything. Nothing is sent from here.",
             20.0f, theme::text_primary(), theme::type::SM, "triage_ask_1");

        auto actions = div(
            ctx, mk(panel.ent(), 40),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(38)})
                .with_margin(Margin{.top = pixels(10)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_render_layer(11)
                .with_debug_name("triage_actions"));
        auto cancel = button(
            ctx, mk(actions.ent(), 1),
            ComponentConfig{}
                .with_label("Cancel")
                .with_size(ComponentSize{pixels(90), pixels(28)})
                .with_margin(Margin{.right = pixels(8)})
                .with_transparent_bg()
                .with_border(theme::border_raised(), pixels(1.0f))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_corner_radius(6.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_render_layer(11)
                .with_debug_name("triage_cancel"));
        if (cancel) {
            app->showTriage = false;
            collected_ = false;
            return;
        }
        // A description is the one thing the logs can't supply, so the
        // draft waits for it.
        const bool ready = app->triageText.find_first_not_of(" \t\r\n") !=
                           std::string::npos;
        auto draft = button(
            ctx, mk(actions.ent(), 2),
            ComponentConfig{}
                .with_label("Draft in a new thread")
                .with_size(ComponentSize{pixels(190), pixels(28)})
                .with_custom_background(ready ? theme::accent()
                                              : theme::panel_bg_2())
                .with_custom_text_color(
                    ready ? theme::Color{255, 255, 255, 255}
                          : theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_corner_radius(6.0f)
                .with_disabled(!ready)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_render_layer(11)
                .with_debug_name("triage_draft"));
        if (draft && ready) {
            app->requestNewThreadDraft = hanabi::triage::compose_draft(
                app->triageText, hanabi::macos_version(), logs_,
                hanabi::triage::home_dir());
            app->requestNewThread = true;
            app->triageText.clear();
            app->showTriage = false;
            collected_ = false;
        }
    }

   private:
    bool collected_ = false;
    hanabi::triage::Collection logs_;
};

}  // namespace ecs
