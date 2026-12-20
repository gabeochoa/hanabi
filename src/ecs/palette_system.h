#pragma once

// ---------------------------------------------------------------------------
// The command palette (Cmd+K).
//
// Everything this app can do is behind a chord nobody has memorised or a menu
// nobody opens — the shortcuts sheet exists precisely because the bindings are
// invisible. The palette is the other half of that answer: type what you want
// instead of remembering where it lives.
//
// It searches two things at once, because that is what the question "where is
// the thing I want" actually means: the app's own actions, and your threads.
// A thread row opens the thread; an action row does the action.
//
// It deliberately does NOT own any behaviour of its own. Every row sets the
// same request flag the button or the chord sets, so the palette can never
// drift from what the app does — a row that stopped working would be a row
// whose feature stopped working.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "../keys.h"
#include "../palette_rows.h"
#include "../ui/overlay_lifecycle.h"
#include "../ui/secondary_surface.h"
#include "command_system.h"
#include "keyboard_focus.h"
#include "../util/format.h"
#include "../util/prof.h"
#include "components.h"
#include "../ui/edged_field.h"
#include "ui_imports.h"

namespace ecs {

struct PaletteSystem : afterhours::System<UIContext<InputAction>> {
    struct Row {
        std::string label;
        std::string hint;
        std::optional<hanabi::shortcuts::Command> command;
        std::string arg;
    };

    static constexpr float kPanelW = 560.0f;
    static constexpr float kFieldH = hanabi::surface::kFieldH;
    static constexpr float kRowH = hanabi::surface::kMenuRowH;
    static constexpr size_t kMaxRows = 8;

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        auto* layout = find_singleton<LayoutComponent>();
        if (!app) return;

        const bool justOpened = app->paletteOpen && !wasOpen_;
        wasOpen_ = app->paletteOpen;
        if (!app->paletteOpen) return;
        if (justOpened) focusFrames_ = 3;

        if (app->escape == EscapeIntent::ClosePalette) {
            close(*app);
            return;
        }

        const std::vector<Row> rows = build_rows(*app);

        // The palette owns the arrows while it is up, even though its field
        // holds the caret — moving the selection is what Up/Down mean here
        // (arrow_system.h ranks it above the text field for that reason).
        if (app->arrow == ArrowIntent::Palette && !rows.empty()) {
            app->paletteIndex += app->arrowDelta;
            if (app->paletteIndex < 0) app->paletteIndex = 0;
            if (app->paletteIndex >= static_cast<int>(rows.size()))
                app->paletteIndex = static_cast<int>(rows.size()) - 1;
        }
        if (app->activate == ActivateIntent::Palette && !rows.empty()) {
            const size_t i = static_cast<size_t>(std::clamp(
                app->paletteIndex, 0, static_cast<int>(rows.size()) - 1));
            run(rows[i], *app, layout);
            return;
        }

        Entity& uiRoot = ui_imm::getUIRootEntity();
        const float sw =
            hanabi::viewport::width();
        const float sh =
            hanabi::viewport::height();

        const size_t visibleRows = std::min(rows.size(), kMaxRows);
        const float wantedH =
            hanabi::surface::kSheetPadV * 2.0f +
            hanabi::surface::kHeaderH + kFieldH + 8.0f +
            kRowH * static_cast<float>(std::max<size_t>(visibleRows, 1));
        const hanabi::surface::Rect panelRect =
            hanabi::surface::top_centered(sw, sh, kPanelW, wantedH);
        const float contentW =
            panelRect.width - hanabi::surface::kSheetPadH * 2.0f;

        auto backdrop = button(
            ctx, mk(uiRoot, 8300),
            hanabi::surface::scrim(sw, sh, 10)
                .with_debug_name("palette_backdrop"));
        if (hanabi::overlay::dismisses(static_cast<bool>(backdrop),
                                       ctx.mouse.pos.x, ctx.mouse.pos.y,
                                       panelRect)) {
            close(*app);
            return;
        }

        auto panel = div(
            ctx, mk(uiRoot, 8310),
            hanabi::surface::sheet(panelRect, 11)
                .with_debug_name("palette_panel"));

        auto header = div(ctx, mk(panel.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(hanabi::surface::kHeaderH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("palette_header"));
        div(ctx, mk(header.ent(), 1),
            ComponentConfig{}
                .with_label("Command palette")
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(hanabi::surface::kTitleH)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(FontSize::Large)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("palette_title"));
        div(ctx, mk(header.ent(), 2),
            ComponentConfig{}
                .with_label("Run an action or open a conversation")
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(hanabi::surface::kSubtitleH)})
                .with_margin(Margin{.top = pixels(4)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("palette_subtitle"));

        const std::string before = app->paletteQuery;
        auto input = hanabi::ui::edged_text_input(
            ctx, mk(panel.ent(), 2), app->paletteQuery,
            hanabi::surface::field(contentW, 11), "palette_input",
            hanabi::surface::kFieldH * hanabi::surface::kFieldFontRatio);
        if (focusFrames_ > 0) {
            --focusFrames_;
            ctx.set_focus(focusable_field(input.ent()));
        }
        if (app->paletteQuery != before) app->paletteIndex = 0;

        const float listH = std::max(
            kRowH, panelRect.height - hanabi::surface::kSheetPadV * 2.0f -
                       hanabi::surface::kHeaderH - kFieldH - 8.0f);
        auto list = div(ctx, mk(panel.ent(), 3),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(contentW), pixels(listH)})
                .with_margin(Margin{.top = pixels(8)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_overflow(Overflow::Scroll, Axis::Y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("palette_results"));
        hanabi::surface::edge_fades(ctx, panel.ent(), 4, list.ent(),
                                    theme::panel_bg(), 12, "palette_fades");

        if (rows.empty()) {
            div(ctx, mk(list.ent(), 2),
                ComponentConfig{}
                    .with_label("No matches. Try an action or conversation title.")
                    .with_size(ComponentSize{pixels(contentW), pixels(kRowH)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_render_layer(11)
                    .with_debug_name("palette_empty"));
            return;
        }

        for (size_t i = 0; i < rows.size() && i < kMaxRows; ++i) {
            const bool selected = static_cast<int>(i) == app->paletteIndex;
            auto row = button(
                ctx, mk(list.ent(), 100 + static_cast<int>(i)),
                hanabi::surface::option_row(contentW, kRowH, selected, 11)
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_debug_name("palette_row_" + std::to_string(i)));

            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(rows[i].label)
                    .with_size(ComponentSize{pixels(contentW - 126.0f),
                                             pixels(18)})
                    .with_margin(Margin{.left = pixels(10)})
                    .with_transparent_bg()
                    .with_custom_text_color(selected ? theme::text_primary()
                                                     : theme::text_secondary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_render_layer(11)
                    .with_debug_name("palette_label_" + std::to_string(i)));

            if (!rows[i].hint.empty())
                div(ctx, mk(row.ent(), 2),
                    ComponentConfig{}
                        .with_label(rows[i].hint)
                        .with_size(ComponentSize{pixels(100), pixels(16)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_faint())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Right)
                        .with_roundness(0.0f)
                        .with_render_layer(11)
                        .with_debug_name("palette_hint_" +
                                         std::to_string(i)));

            if (row) {
                run(rows[i], *app, layout);
                return;
            }
        }
    }

  private:
    static void close(AppComponent& app) {
        app.paletteOpen = false;
        app.paletteQuery.clear();
        app.paletteIndex = 0;
    }

    // Actions first, then threads: an action is a fixed short list the user
    // can learn, and burying it under 2000 thread titles would make the
    // palette a thread switcher with some commands hidden at the bottom.
    static std::vector<Row> build_rows(const AppComponent& app) {
        const std::string q = fmtutil::to_lower(app.paletteQuery);
        std::vector<Row> out;
        unsigned long long considered = 0;

        for (const auto& item : hanabi::shortcuts::kDefinitions) {
            if (!hanabi::palette_rows::lists(item) || !fmtutil::contains_lower(item.title, q))
                continue;
            out.push_back({std::string(item.title),
                           hanabi::shortcuts::display(
                               Settings::get().get_shortcut(item.command)),
                           item.command, ""});
        }

        for (const auto& s : app.sessions) {
            if (out.size() >= kMaxRows) break;
            ++considered;
            if (s.title.empty() || !fmtutil::contains_lower(s.title, q))
                continue;
            out.push_back({s.title, fmtutil::relative_time(s.updated_at),
                           std::nullopt, s.id});
        }
        // Sub-agents (the reference's D123317198): listed only while the
        // sidebar shows them, or when one is already an open tab. The main
        // catalog above carries none, so this is the only way one is listed.
        if (!app.subagentSessions.empty() && out.size() < kMaxRows) {
            std::set<std::string> openTabs;
            if (!app.subagentSidebarOpen)
                for (auto& ref : afterhours::EntityQuery({.force_merge = true})
                                     .whereHasComponent<Tab>()
                                     .gen())
                    openTabs.insert(ref.get().get<Tab>().sessionId);
            for (const auto& s : app.subagentSessions) {
                if (out.size() >= kMaxRows) break;
                if (!app.subagentSidebarOpen && openTabs.count(s.id) == 0) continue;
                ++considered;
                if (s.title.empty() || !fmtutil::contains_lower(s.title, q)) continue;
                out.push_back({s.title, fmtutil::relative_time(s.updated_at), std::nullopt, s.id});
            }
        }
        // What the filter actually looked at. alloc_gate's palette2000 arm
        // gates a per-candidate cost, so it needs to know the fixture produced
        // candidates: a palette that failed to open allocates nothing and
        // would pass the arm while measuring an empty room.
        hanabi::prof::tick("palette.candidates", considered);
        return out;
    }

    // Every action here is the SAME request the button or the chord raises.
    // The palette adds a way in, never a second implementation.
    static void run(const Row& row, AppComponent& app,
                    LayoutComponent* layout) {
        if (row.command.has_value())
            ecs::commands::dispatch(*row.command, app, layout);
        else
            app.requestOpenTab = row.arg;
        close(app);
    }

    bool wasOpen_ = false;
    int focusFrames_ = 0;
};

}  // namespace ecs
