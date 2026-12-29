#pragma once

// The keyboard cheat sheet (Cmd+/), generated from the menu.
//
// It used to be a second recorder in two columns, with a hardcoded reference
// column whose "Anywhere on the desktop" rows named Cmd+Shift+N and
// Cmd+Shift+K whatever the reader had rebound them to, or whether they were
// off. Now it's the reference's sheet at the preview's size: globals first,
// then each menu with its commands in title order, chords as boxed keycaps,
// and a filter that requires every typed word to match. Switched-off commands
// are absent because the app isn't listening for them. Editing keys keep a
// section at the end -- the reference doesn't have one, and it's useful --
// while recording itself lives in Settings, where the switches are.

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "../global_hotkeys.h"
#include "../keys.h"
#include "../menu_catalog.h"
#include "../settings.h"
#include "../ui/control_state.h"
#include "../ui/edged_field.h"
#include "../ui/icons.h"
#include "../ui/overlay_lifecycle.h"
#include "../ui/screen_capture.h"
#include "../ui/secondary_surface.h"
#include "keycap_row.h"
#include "keyboard_focus.h"
#include "ui_imports.h"

namespace ecs {

struct ShortcutsSystem : afterhours::System<UIContext<InputAction>> {
    struct ReferenceRow {
        std::string_view keys;
        std::string_view title;
    };

    static constexpr std::array<ReferenceRow, 14> kReferenceRows{{
        {"", "Editing text"},
        {"Opt Left/Right", "Move a word"},
        {"Opt Backspace", "Delete the word before"},
        {"Opt Delete", "Delete the word after"},
        {"Cmd Left/Right", "Start or end of the line"},
        {"Cmd Backspace", "Delete back to the line start"},
        {"Cmd A", "Select everything in the field"},
        {"Shift + a move", "Select as you go"},
        {"", "Reading and composing"},
        {"Return", "Send or insert a line, as configured"},
        {"Home / End", "Jump to the start or the newest"},
        {"Page Up / Down", "Move a screenful"},
        {"Up / Down", "Move a few lines"},
        {"Cmd C", "Copy the selected text"},
    }};

    static constexpr float kPanelW = 620.0f;
    static constexpr float kPanelH = 560.0f;
    static constexpr float kHeaderH = 62.0f;
    static constexpr float kFilterH = 44.0f;
    static constexpr float kRowH = 30.0f;
    static constexpr float kSectionH = 38.0f;

    struct Row {
        std::string title;
        std::string chord;
        std::string debug;
    };

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        if (app == nullptr) return;
        if (!app->showShortcuts) {
            wasOpen_ = false;
            return;
        }
        if (!wasOpen_) {
            wasOpen_ = true;
            focusFrames_ = 3;
            app->shortcutsFilter.clear();
        }
        ctx.theme.background = theme::panel_bg();
        ctx.theme.font_muted = theme::text_secondary();
        if (app->escape == EscapeIntent::CloseShortcuts) {
            close(*app);
            return;
        }

        Entity& uiRoot = ui_imm::getUIRootEntity();
        const auto panelRect = hanabi::surface::centered(
            hanabi::viewport::width(), hanabi::viewport::height(), kPanelW, kPanelH);
        auto backdrop = button(
            ctx, mk(uiRoot, 8300),
            hanabi::surface::scrim(hanabi::viewport::width(),
                                   hanabi::viewport::height(), 10)
                .with_debug_name("shortcuts_backdrop"));
        if (hanabi::overlay::dismisses(static_cast<bool>(backdrop), ctx.mouse.pos.x,
                                       ctx.mouse.pos.y, panelRect)) {
            close(*app);
            return;
        }
        auto panel = div(ctx, mk(uiRoot, 8310),
                         hanabi::surface::sheet(panelRect, 11)
                             .with_debug_name("shortcuts_panel"));
        const float contentW = panelRect.width - hanabi::surface::kSheetPadH * 2.0f;
        render_header(ctx, panel.ent(), *app, contentW);
        if (!app->showShortcuts) return;

        auto cols = div(
            ctx, mk(panel.ent(), 3),
            ComponentConfig{}
                .with_size(ComponentSize{
                    pixels(contentW),
                    pixels(panelRect.height - hanabi::surface::kSheetPadV * 2.0f -
                           kHeaderH - kFilterH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_overflow(Overflow::Scroll, Axis::Y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(11)
                .with_debug_name("shortcuts_cols"));
        hanabi::surface::edge_fades(ctx, panel.ent(), 4, cols.ent(),
                                    theme::panel_bg(), 12, "shortcuts_fades");
        int id = 1;
        const std::string& query = app->shortcutsFilter;
        const auto section_rows = [&](const std::string& title,
                                      const std::vector<Row>& rows) {
            std::vector<Row> kept;
            for (const Row& r : rows)
                if (hanabi::menu_catalog::filter_matches(
                        title + " " + r.title + " " + r.chord, query))
                    kept.push_back(r);
            if (kept.empty()) return;
            section(ctx, cols.ent(), id++, title, contentW);
            for (const Row& r : kept) row(ctx, cols.ent(), id++, r, contentW);
        };

        // Every global this build registers, at the shortcut it actually holds.
        std::vector<Row> globals;
        for (const auto& g : hanabi::globals::kDefinitions)
            if (Settings::get().get_global_enabled(g.slot))
                globals.push_back({std::string(g.title),
                                   hanabi::shortcuts::display(
                                       Settings::get().get_global_shortcut(g.slot)),
                                   std::string("shortcuts_global_") + std::string(g.key)});
        if (Settings::get().get_capture_hotkey_enabled())
            globals.push_back({"Screenshot to composer",
                               hanabi::capture_shortcut::display(
                                   Settings::get().get_capture_shortcut()),
                               "shortcuts_global_capture"});
        section_rows("Global (work anywhere)", globals);

        for (const auto& menu : hanabi::menu_catalog::menus()) {
            std::vector<Row> rows;
            for (const auto& entry : menu.items) {
                using Kind = hanabi::menu_catalog::Item::Kind;
                if (entry.kind == Kind::Command) {
                    const auto bound = Settings::get().get_shortcut(entry.command);
                    if (bound.empty() || !Settings::get().get_shortcut_enabled(entry.command))
                        continue;
                    const auto& def = hanabi::shortcuts::definition(entry.command);
                    rows.push_back({std::string(def.title),
                                    hanabi::shortcuts::display(bound),
                                    std::string("shortcut_keys_") + std::string(def.key)});
                } else if (entry.kind == Kind::System && !entry.chord.empty() &&
                           (entry.selector == "onQuit:" || entry.selector == "undo:" ||
                            entry.selector == "redo:" || entry.selector == "cut:" ||
                            entry.selector == "copy:" || entry.selector == "paste:" ||
                            entry.selector == "selectAll:")) {
                    rows.push_back({hanabi::menu_catalog::title_of(entry),
                                    hanabi::shortcuts::display(entry.chord),
                                    "shortcuts_system_" + std::string(entry.selector)});
                }
            }
            std::sort(rows.begin(), rows.end(),
                      [](const Row& a, const Row& b) { return a.title < b.title; });
            section_rows(hanabi::menu_catalog::named(menu.title, "Hanabi"), rows);
        }

        // Triage commands that are on, because a sheet that says "menu
        // commands and global chords" shouldn't then hide twelve letters.
        std::vector<Row> triage;
        for (const auto& d : hanabi::triage::kDefinitions)
            if (Settings::get().get_triage_enabled(std::string(d.key)))
                triage.push_back({std::string(d.label),
                                  hanabi::triage::display(hanabi::triage::parse_binding(
                                      Settings::get().get_triage_binding(std::string(d.key)))),
                                  std::string("shortcuts_triage_") + std::string(d.key)});
        section_rows("Inbox triage", triage);

        std::string open;
        std::vector<Row> reference;
        int referenceAt = 0;
        const auto flush = [&] {
            if (!open.empty()) section_rows(open, reference);
            reference.clear();
        };
        for (const auto& r : kReferenceRows) {
            if (r.keys.empty()) {
                flush();
                open = r.title;
            } else {
                reference.push_back({std::string(r.title), std::string(r.keys),
                                     "shortcuts_reference_" +
                                         std::to_string(referenceAt) + "_key"});
            }
            ++referenceAt;
        }
        flush();
    }

   private:
    bool wasOpen_ = false;
    int focusFrames_ = 0;

    static void close(AppComponent& app) {
        app.showShortcuts = false;
        app.shortcutsFilter.clear();
    }

    void render_header(UIContext<InputAction>& ctx, Entity& parent,
                       AppComponent& app, float contentW) {
        auto header = div(ctx, mk(parent, 1),
                          ComponentConfig{}
                              .with_size(ComponentSize{pixels(contentW), pixels(kHeaderH)})
                              .with_flex_direction(FlexDirection::Column)
                              .with_flex_wrap(FlexWrap::NoWrap)
                              .with_transparent_bg()
                              .with_roundness(0.0f)
                              .with_debug_name("shortcuts_header"));
        auto titleRow = div(ctx, mk(header.ent(), 1),
                            ComponentConfig{}
                                .with_size(ComponentSize{pixels(contentW), pixels(30)})
                                .with_flex_direction(FlexDirection::Row)
                                .with_flex_wrap(FlexWrap::NoWrap)
                                .with_align_items(AlignItems::Center)
                                .with_transparent_bg()
                                .with_roundness(0.0f)
                                .with_debug_name("shortcuts_title_row"));
        div(ctx, mk(titleRow.ent(), 1),
            ComponentConfig{}
                .with_label("Keyboard Shortcuts")
                .with_size(ComponentSize{pixels(contentW - 36.0f), pixels(28)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::H1)
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("shortcuts_title"));
        auto closeButton = button(
            ctx, mk(titleRow.ent(), 2),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(28), pixels(28)})
                .with_custom_background(theme::panel_bg())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_on_draw_fg(hanabi::icons::draw_fg("close", "\xc3\x97",
                                                       theme::text_secondary(), 14.0f))
                .with_debug_name("shortcuts_close"));
        // Which list this is, rather than implying it's every key there is.
        div(ctx, mk(header.ent(), 2),
            ComponentConfig{}
                .with_label("Menu commands and global chords")
                .with_size(ComponentSize{pixels(contentW), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("shortcuts_subtitle"));
        if (closeButton) {
            close(app);
            return;
        }
        auto filter = div(ctx, mk(parent, 2),
                          ComponentConfig{}
                              .with_size(ComponentSize{pixels(contentW), pixels(kFilterH)})
                              .with_flex_direction(FlexDirection::Row)
                              .with_flex_wrap(FlexWrap::NoWrap)
                              .with_align_items(AlignItems::Center)
                              .with_transparent_bg()
                              .with_roundness(0.0f)
                              .with_debug_name("shortcuts_filter_row"));
        auto input = hanabi::ui::edged_text_input(
            ctx, mk(filter.ent(), 1), app.shortcutsFilter,
            ComponentConfig{}
                .with_size(ComponentSize{pixels(contentW), pixels(28)})
                .with_render_layer(11),
            "shortcuts_filter", theme::type::MD, "Filter", false);
        if (focusFrames_ > 0) {
            --focusFrames_;
            ctx.set_focus(focusable_field(input.ent()));
        }
    }

    static void section(UIContext<InputAction>& ctx, Entity& parent, int id,
                        std::string_view title, float width) {
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label(fmtutil::to_upper(std::string(title)))
                .with_size(ComponentSize{pixels(width), pixels(kSectionH)})
                .with_padding(Padding{.top = pixels(14)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_font_weight(theme::type::EMPHASIS)
                .with_letter_spacing(0.8f)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("shortcuts_section"));
    }

    static void row(UIContext<InputAction>& ctx, Entity& parent, int id,
                    const Row& r, float width) {
        auto line = div(ctx, mk(parent, id),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(width), pixels(kRowH)})
                            .with_flex_direction(FlexDirection::Row)
                            .with_flex_wrap(FlexWrap::NoWrap)
                            .with_align_items(AlignItems::Center)
                            .with_justify_content(JustifyContent::SpaceBetween)
                            .with_transparent_bg()
                            .with_roundness(0.0f)
                            .with_debug_name(r.debug + "_row"));
        div(ctx, mk(line.ent(), 1),
            ComponentConfig{}
                .with_label(r.title)
                .with_size(ComponentSize{pixels(width - 190.0f), pixels(22)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::MD)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(r.debug + "_label"));
        auto caps = div(ctx, mk(line.ent(), 2),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(180), pixels(keycap_row::kCapH)})
                            .with_flex_direction(FlexDirection::Row)
                            .with_flex_wrap(FlexWrap::NoWrap)
                            .with_align_items(AlignItems::Center)
                            .with_justify_content(JustifyContent::FlexEnd)
                            .with_transparent_bg()
                            .with_roundness(0.0f)
                            .with_debug_name(r.debug + "_caps"));
        keycap_row::render(ctx, caps.ent(), 1, r.chord, r.debug, true);
    }
};

}  // namespace ecs
