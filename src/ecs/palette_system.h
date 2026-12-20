#pragma once

// ---------------------------------------------------------------------------
// The command palette (Cmd+K), at the preview's geometry.
//
// A 620pt panel over the content, 38pt rows nine at a time, a footer that
// says how many there are. It searches the app's own menu, threads and
// open tabs, settings panes and rows, saved views and Spaces, and a typed
// diff or task number -- ranked in palette_rank.h, where the score and the
// orders are unit-tested. The eight-command cap and the selection that
// walked off screen were defects, and neither survives: the local list is
// uncapped, the results scroll for real under nine rows' worth of panel,
// and selection follows a row's identity as results change.
//
// Afterhours has one window, so this cannot be the reference's
// nonactivating floating panel that joins full-screen apps: it's the panel
// drawn in the window, centered over content excluding the sidebar, and
// the upstream limit is filed in the lane report rather than faked.
//
// It owns no behaviour of its own. Every row sets the same request the
// button or the chord sets.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "../keys.h"
#include "../palette_rank.h"
#include "../palette_rows.h"
#include "../settings.h"
#include "../ui/icons.h"
#include "../ui/keycaps.h"
#include "../ui/link_detect.h"
#include "../ui/overlay_lifecycle.h"
#include "../ui/read_cursor.h"
#include "../ui/saved_views.h"
#include "../ui/secondary_surface.h"
#include "../ui/settings_catalog.h"
#include "command_system.h"
#include "components.h"
#include "keyboard_focus.h"
#include "sidebar_buckets.h"
#include "surface_tabs.h"
#include "../ui/edged_field.h"
#include "../util/prof.h"
#include "ui_imports.h"

namespace ecs {

struct PaletteSystem : afterhours::System<UIContext<InputAction>> {
    static constexpr float kPanelW = 620.0f;
    static constexpr float kRowH = 38.0f;
    static constexpr std::size_t kVisible = 9;

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        hanabi::prof::Scope _sys("system.palette");
        auto* app = find_singleton<AppComponent>();
        auto* layout = find_singleton<LayoutComponent>();
        if (!app) return;
        const bool justOpened = app->paletteOpen && !wasOpen_;
        wasOpen_ = app->paletteOpen;
        if (!app->paletteOpen) return;
        if (justOpened) {
            focusFrames_ = 3;
            centerPending_ = true;
        }
        if (app->escape == EscapeIntent::ClosePalette) {
            close(*app);
            return;
        }

        const std::vector<hanabi::palette::Row>& rows = ranked(*app);
        // Selection follows identity; the index is derived each frame.
        int index = 0;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].id == app->paletteCursorId) index = static_cast<int>(i);
        if (app->arrow == ArrowIntent::Palette && !rows.empty()) {
            index = std::clamp(index + app->arrowDelta, 0,
                               static_cast<int>(rows.size()) - 1);
            app->paletteCursorId = rows[static_cast<std::size_t>(index)].id;
            centerPending_ = true;
        }
        app->paletteIndex = index;
        if (app->activate == ActivateIntent::Palette && !rows.empty()) {
            const auto row = rows[static_cast<std::size_t>(index)];
            run(row, *app, layout);
            return;
        }

        Entity& uiRoot = ui_imm::getUIRootEntity();
        const float sw = hanabi::viewport::width();
        const float sh = hanabi::viewport::height();
        const std::size_t visible = std::min(rows.size(), kVisible);
        const float listH = rows.empty()
                                ? 58.0f
                                : (visible == kVisible
                                       ? 342.0f
                                       : static_cast<float>(visible) * kRowH + 8.0f);
        const float noticeH = app->paletteNotice.empty() ? 0.0f : 34.0f;
        const float panelH = noticeH + 52.0f + 1.0f + listH + 1.0f + 38.0f;
        // Centered over window content excluding the sidebar, clamped
        // inside the window, top a fifth of the way down.
        const float contentX = layout != nullptr && layout->sidebarShown
                                   ? layout->sidebar.x + layout->sidebar.width
                                   : 0.0f;
        float x = contentX + (sw - contentX - kPanelW) * 0.5f;
        x = std::clamp(x, 8.0f, std::max(8.0f, sw - kPanelW - 8.0f));
        // The top a fifth of the way down, clamped inside the window.
        // The old -18% of the panel had no source and drifted with height.
        const float y = std::clamp(sh * 0.2f, 8.0f,
                                   std::max(8.0f, sh - panelH - 8.0f));
        const hanabi::surface::Rect rect{x, y, std::min(kPanelW, sw - 16.0f), panelH};

        auto backdrop = button(ctx, mk(uiRoot, 8300),
                               hanabi::surface::scrim(sw, sh, 10)
                                   .with_debug_name("palette_backdrop"));
        if (hanabi::overlay::dismisses(static_cast<bool>(backdrop),
                                       ctx.mouse.pos.x, ctx.mouse.pos.y, rect)) {
            close(*app);
            return;
        }
        auto panel = div(ctx, mk(uiRoot, 8310),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rect.width), pixels(rect.height)})
                .with_absolute_position()
                .with_translate(rect.x, rect.y)
                .with_custom_background(theme::header())
                .with_border(theme::hairline_on(theme::header()), pixels(1.0f))
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_soft_shadow(0.0f, 6.0f, 24.0f,
                                  theme::color::to_color(theme::color::kBlack, 0.32))
                .with_corner_radius(10.0f)
                .with_render_layer(11)
                .with_debug_name("palette_panel"));

        int slot = 1;
        if (!app->paletteNotice.empty())
            div(ctx, mk(panel.ent(), slot++),
                ComponentConfig{}
                    .with_label(app->paletteNotice)
                    .with_size(ComponentSize{pixels(rect.width - 28.0f), pixels(34)})
                    .with_margin(Margin{.left = pixels(14)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::destructive())
                    .with_font_size(theme::type::CAPTION)
                    .with_alignment(TextAlignment::Left)
                    .with_render_layer(11)
                    .with_debug_name("palette_notice"));

        auto head = div(ctx, mk(panel.ent(), slot++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rect.width), pixels(52)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(14), .right = pixels(14)})
                .with_transparent_bg()
                .with_debug_name("palette_head"));
        div(ctx, mk(head.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(20), pixels(28)})
                .with_transparent_bg()
                .with_on_draw_fg([](RectangleType rc) {
                    hanabi::icons::draw_at("search", rc.x + rc.width * 0.5f,
                                           rc.y + rc.height * 0.5f, 13.0f,
                                           theme::text_secondary());
                })
                .with_debug_name("palette_icon"));
        const std::string before = app->paletteQuery;
        auto input = hanabi::ui::edged_text_input(
            ctx, mk(head.ent(), 2), app->paletteQuery,
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rect.width - 52.0f), pixels(28)})
                .with_margin(Margin{.left = pixels(8)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(11),
            "palette_input", theme::type::LG,
            "Search Hanabi or start a session", false);
        if (focusFrames_ > 0) {
            --focusFrames_;
            ctx.set_focus(focusable_field(input.ent()));
        }
        ctx.theme.focus_ring_thickness = 0.0f;  // the panel is the box
        const bool queryChanged = app->paletteQuery != before;
        if (queryChanged) {
            app->paletteCursorId.clear();
            app->paletteIndex = 0;
            // Not this frame: `rows` still ranks the old query, so
            // centring now would aim at a selection about to be replaced.
            centerPending_ = true;
        }
        divider_line(ctx, panel.ent(), slot++, rect.width);

        // A real scroller over the uncapped list, nine rows tall.
        //
        // d84935c8 made this a nine-row window that only arrows could
        // move, and dropped the fades with it: a wheel did nothing and
        // nothing said more rows waited. The panel height didn't change
        // -- 9 x 38 = 342, fewer rows at count x 38 + 8 -- but the
        // content under it is the whole list now. Two spacers stand in
        // for the rows not built, so the content size, the clamp and
        // where a row lands are what building 9,000 rows would give,
        // at the cost of the screenful (the sidebar's row_window rule).
        auto list = div(ctx, mk(panel.ent(), slot++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rect.width), pixels(listH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_overflow(Overflow::Scroll, Axis::Y)
                .with_padding(Padding{.top = pixels(visible == kVisible ? 0.0f : 4.0f),
                                  .bottom = pixels(visible == kVisible ? 0.0f : 4.0f)})
                .with_transparent_bg()
                .with_debug_name("palette_results"));
        hanabi::apply_scroll_prefs(list.ent());
        hanabi::surface::edge_fades(ctx, panel.ent(), slot++, list.ent(),
                                    theme::header(), 12, "palette_fades");

        // Selection scrolls to centre, but only when the selection is
        // what moved -- an arrow, a new query, the open itself. Doing it
        // every frame is the old window again, with the wheel fighting
        // the cursor for the same offset.
        float offset = 0.0f;
        float target = 0.0f;
        const float contentH = static_cast<float>(rows.size()) * kRowH;
        if (list.ent().has<afterhours::ui::HasScrollView>()) {
            auto& sv = list.ent().get<afterhours::ui::HasScrollView>();
            if (centerPending_ && !queryChanged) {
                centerPending_ = false;
                const float centred =
                    (static_cast<float>(index) - 4.0f) * kRowH;
                const float want = std::clamp(
                    centred, 0.0f, std::max(0.0f, contentH - listH));
                sv.scroll_offset.y = want;
                hanabi::set_scroll_target_y(sv, want);
            }
            offset = std::clamp(sv.scroll_offset.y, 0.0f,
                                std::max(0.0f, contentH - listH));
            // The build runs before ease_scroll, so cover where the
            // offset is headed as well as where it is -- bounded, or a
            // fling across the catalog builds the catalog.
            target = std::clamp(sv.scroll_target.y,
                                offset - 12.0f * kRowH,
                                offset + 12.0f * kRowH);
            target = std::clamp(target, 0.0f,
                                std::max(0.0f, contentH - listH));
        }
        const float builtTop = std::min(offset, target);
        const float builtBottom = std::max(offset, target) + listH;
        const std::size_t first = rows.empty() ? 0 : std::min(
            rows.size() - 1,
            static_cast<std::size_t>(builtTop / kRowH));
        const std::size_t last = std::min(
            rows.size(),
            static_cast<std::size_t>(
                (builtBottom + kRowH - 0.01f) / kRowH));
        const auto spacer = [&](int id, std::size_t count) {
            if (count == 0) return;
            div(ctx, mk(list.ent(), id),
                ComponentConfig{}
                    .with_size(ComponentSize{
                        percent(1.0f),
                        pixels(static_cast<float>(count) * kRowH)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("palette_row_spacer"));
        };
        spacer(2, first);
        if (rows.empty()) {
            div(ctx, mk(list.ent(), 1),
                ComponentConfig{}
                    .with_label("No matches")
                    .with_size(ComponentSize{pixels(rect.width - 28.0f), pixels(40)})
                    .with_margin(Margin{.left = pixels(14), .top = pixels(8)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_render_layer(11)
                    .with_debug_name("palette_empty"));
        }
        for (std::size_t i = first; i < last; ++i) {
            const auto& r = rows[i];
            const bool selected = static_cast<int>(i) == index;
            auto row = div(ctx, mk(list.ent(), 100 + static_cast<int>(i - first)),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(rect.width - 12.0f), pixels(kRowH)})
                    .with_margin(Margin{.left = pixels(6), .right = pixels(6)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_padding(Padding{.left = pixels(6), .right = pixels(6)})
                    .with_custom_background(selected ? theme::selected_on(theme::header())
                                                     : theme::Color{0, 0, 0, 0})
                    .with_custom_hover_bg(theme::hover_over(theme::header()))
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_corner_radius(6.0f)
                    .with_render_layer(11)
                    .with_debug_name("palette_row_" + std::to_string(i)));
            row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            const std::string glyph = glyph_for(r.kind);
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(16), pixels(20)})
                    .with_transparent_bg()
                    .with_on_draw_fg([glyph, selected](RectangleType rc) {
                        hanabi::icons::draw_at(
                            glyph, rc.x + rc.width * 0.5f,
                            rc.y + rc.height * 0.5f, 12.0f,
                            selected ? theme::accent() : theme::text_secondary());
                    })
                    .with_debug_name("palette_glyph"));
            const float rightW = r.chord.empty() ? 96.0f : 110.0f;
            auto words = div(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(rect.width - 12.0f - 16.0f - 10.0f - rightW - 12.0f),
                                             pixels(kRowH - 4.0f)})
                    .with_margin(Margin{.left = pixels(10)})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_justify_content(JustifyContent::Center)
                    .with_transparent_bg()
                    .with_debug_name("palette_words"));
            {
                ComponentConfig cfg = ComponentConfig{}
                    .with_label(r.title)
                    .with_size(ComponentSize{percent(1.0f), pixels(18)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_render_layer(11)
                    .with_debug_name("palette_label_" + std::to_string(i));
                if (selected) cfg.with_font_weight(theme::type::EMPHASIS);
                div(ctx, mk(words.ent(), 1), cfg);
            }
            if (!r.detail.empty())
                div(ctx, mk(words.ent(), 2),
                    ComponentConfig{}
                        .with_label(r.detail)
                        .with_size(ComponentSize{percent(1.0f), pixels(14)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_faint())
                        .with_font_size(theme::type::CAPTION)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_render_layer(11)
                        .with_debug_name("palette_detail"));
            if (!r.chord.empty()) {
                auto caps = div(ctx, mk(row.ent(), 3),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(rightW), pixels(20)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_align_items(AlignItems::Center)
                        .with_justify_content(JustifyContent::FlexEnd)
                        .with_transparent_bg()
                        .with_debug_name("palette_chord"));
                int capId = 1;
                for (const auto& cap : hanabi::keycaps::split(r.chord))
                    div(ctx, mk(caps.ent(), capId++),
                        ComponentConfig{}
                            .with_label(cap.text)
                            .with_size(ComponentSize{pixels(std::max(20.0f, 10.0f + static_cast<float>(cap.text.size()) * 7.0f)), pixels(18)})
                            .with_margin(Margin{.left = pixels(3)})
                            .with_custom_background(theme::hover_over(theme::header()))
                            .with_border(theme::hairline_on(theme::header()), pixels(1.0f))
                            .with_custom_text_color(theme::text_secondary())
                            .with_font_size(theme::type::CAPTION)
                            .with_alignment(TextAlignment::Center)
                            .with_corner_radius(4.0f)
                            .with_render_layer(11)
                            .with_debug_name("palette_keycap"));
            } else {
                div(ctx, mk(row.ent(), 3),
                    ComponentConfig{}
                        .with_label(std::string(hanabi::palette::kind_caption(r.kind)))
                        .with_size(ComponentSize{pixels(rightW), pixels(16)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_faint())
                        .with_font_size(theme::type::CAPTION)
                        .with_alignment(TextAlignment::Right)
                        .with_render_layer(11)
                        .with_debug_name("palette_kind"));
            }
            if (row.ent().get<afterhours::ui::HasClickListener>().down) {
                const auto picked = r;
                run(picked, *app, layout);
                return;
            }
        }
        spacer(3, rows.size() - last);
        divider_line(ctx, panel.ent(), slot++, rect.width);
        auto footer = div(ctx, mk(panel.ent(), slot++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rect.width), pixels(38)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(14), .right = pixels(14)})
                .with_transparent_bg()
                .with_debug_name("palette_footer"));
        std::string count = rows.size() > visible
                                ? std::to_string(visible) + " of " +
                                      std::to_string(rows.size())
                                : std::to_string(rows.size());
        if (app->paletteQuery.empty()) count += "   term:  chat:  file:  site:";
        div(ctx, mk(footer.ent(), 1),
            ComponentConfig{}
                .with_label(count)
                .with_size(ComponentSize{pixels(rect.width - 260.0f), pixels(16)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Left)
                .with_render_layer(11)
                .with_debug_name("palette_count"));
        div(ctx, mk(footer.ent(), 2),
            ComponentConfig{}
                .with_label("\xe2\x86\x91\xe2\x86\x93 move   \xe2\x86\xa9 run   esc close")
                .with_size(ComponentSize{pixels(220), pixels(16)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Right)
                .with_render_layer(11)
                .with_debug_name("palette_hints"));
    }

   private:
    static void divider_line(UIContext<InputAction>& ctx, Entity& parent, int id,
                             float w) {
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(1)})
                .with_custom_background(theme::hairline_on(theme::header()))
                .with_roundness(0.0f)
                .with_render_layer(11)
                .with_debug_name("palette_rule"));
    }
    static std::string glyph_for(hanabi::palette::Kind k) {
        using hanabi::palette::Kind;
        switch (k) {
            case Kind::NewSession: return "plus";
            case Kind::Tab: return "layers";
            case Kind::Command: return "sliders";
            case Kind::Settings: return "gear";
            case Kind::View: return "home";
            case Kind::Space: return "network";
            case Kind::Link: return "network";
            case Kind::File: return "drive";
            case Kind::Terminal: return "cpu";
            default: return "chat_bubbles";
        }
    }
    static void close(AppComponent& app) {
        app.paletteOpen = false;
        app.paletteQuery.clear();
        app.paletteIndex = 0;
        app.paletteCursorId.clear();
    }

    const std::vector<hanabi::palette::Row>& ranked(AppComponent& app) {
        const std::string key =
            std::to_string(app.sessionCatalogRevision) + ":" +
            std::to_string(app.subagentCatalogRevision) + ":" +
            std::to_string(app.spacesRevision) + ":" +
            std::to_string(Settings::get().shortcut_revision()) + ":" +
            std::to_string(app.subagentSidebarOpen) + ":" +
            std::to_string(app.showAutomation) + ":" +
            std::to_string(Settings::get().saved_views().shelves().size()) + "\x1f" +
            app.paletteQuery;
        if (key == cacheKey_) return cache_;
        cacheKey_ = key;
        cache_ = build(app);
        return cache_;
    }

    static std::string command_title(const hanabi::shortcuts::Definition& item) {
        using hanabi::shortcuts::Command;
        switch (item.command) {
            case Command::NewTask: return "New Conversation";
            case Command::NewTab: return "New Tab";
            case Command::ToggleSidebar: return "Toggle Sidebar";
            case Command::OpenPalette: return "Command Palette\xe2\x80\xa6";
            case Command::OpenShortcuts: return "Keyboard Shortcuts";
            case Command::FindInThread: return "Find in This Conversation";
            case Command::OpenSettings: return "Settings\xe2\x80\xa6";
            default: return std::string(item.title);
        }
    }
    static std::string status_detail(const api::SessionSummary& s) {
        if (model::is_archived(s)) return "archived";
        if (model::in_blocked_view(s)) return "blocked";
        if (model::in_review_view(s)) return "waiting on you";
        if (s.state == api::ThreadState::Running ||
            s.state == api::ThreadState::Working)
            return "running";
        return s.preview;
    }

    static std::vector<hanabi::palette::Row> build(AppComponent& app) {
        using namespace hanabi::palette;
        std::vector<Row> rows;
        int source = 0;
        const bool typed =
            app.paletteQuery.find_first_not_of(" \t") != std::string::npos;
        // Commands from the live menu's own table, enabled ones only: a
        // command with no current target is absent rather than greyed.
        for (const auto& item : hanabi::shortcuts::kDefinitions) {
            if (!menubar_command_enabled(static_cast<int>(item.command))) continue;
            if (!typed && item.command == hanabi::shortcuts::Command::NewTask) continue;
            Row r;
            r.kind = Kind::Command;
            r.id = "cmd:" + std::to_string(static_cast<int>(item.command));
            r.title = command_title(item);
            r.detail = std::string(item.section);
            r.keywords = std::string(item.title) + " " + std::string(item.key);
            const auto bound = Settings::get().get_shortcut(item.command);
            if (!bound.empty()) r.chord = hanabi::shortcuts::display(bound);
            r.source = source++;
            rows.push_back(std::move(r));
        }
        std::set<std::string> openTabs;
        for (auto& ref : afterhours::EntityQuery({.force_merge = true})
                             .whereHasComponent<Tab>()
                             .gen())
            openTabs.insert(ref.get().get<Tab>().sessionId);
        model::VisibilityRules rules;
        rules.showHidden = Settings::get().get_show_hidden_sessions();
        rules.hidePattern = Settings::get().get_hide_sessions_matching();
        rules.showAutomation = app.showAutomation;
        std::vector<const api::SessionSummary*> sessions;
        for (const auto& s : app.sessions)
            if (!s.title.empty() && model::sidebar_visible(s, rules))
                sessions.push_back(&s);
        std::sort(sessions.begin(), sessions.end(), model::sidebar_before);
        hanabi::prof::tick("palette.candidates", sessions.size());
        for (const auto* s : sessions) {
            Row r;
            const bool tab = openTabs.count(s->id) > 0;
            r.kind = tab ? Kind::Tab : Kind::Thread;
            r.id = (tab ? "tab:" : "thread:") + s->id;
            r.title = std::string(model::display_title_without_hide_prefix(s->title));
            r.detail = status_detail(*s);
            r.source = source++;
            rows.push_back(std::move(r));
        }
        for (const auto& s : app.subagentSessions) {
            const bool tab = openTabs.count(s.id) > 0;
            if (!app.subagentSidebarOpen && !tab) continue;
            if (s.title.empty() || model::is_hidden_session(s, rules)) continue;
            Row r;
            r.kind = tab ? Kind::Tab : Kind::Child;
            r.id = (tab ? "tab:" : "child:") + s.id;
            r.title = s.title;
            const auto* parent = app.find_summary(s.parent_id);
            r.detail = "Sub-agent of " +
                       (parent != nullptr ? parent->title : std::string("a thread"));
            r.source = source++;
            rows.push_back(std::move(r));
        }
        namespace cat = hanabi::settings_catalog;
        for (const auto& pane : cat::kPanes) {
            if (!pane.listed) continue;
            Row r;
            r.kind = Kind::Settings;
            r.id = std::string("settings-pane:") + pane.slug;
            r.title = pane.label;
            r.detail = "Settings";
            r.keywords = std::string(pane.slug) + " " + pane.summary;
            r.source = source++;
            rows.push_back(std::move(r));
        }
        for (const auto& row : cat::kRows) {
            if (!cat::pane_info(row.pane).listed) continue;
            Row r;
            r.kind = Kind::Settings;
            r.id = std::string("settings-row:") + cat::pane_info(row.pane).slug +
                   "|" + row.id;
            r.title = row.title;
            r.detail = std::string("Settings \xe2\x80\xba ") + cat::pane_info(row.pane).label;
            r.keywords = std::string(row.keywords) + " " + row.id;
            r.source = source++;
            rows.push_back(std::move(r));
        }
        for (const auto& v : Settings::get().saved_views().shelves()) {
            Row r;
            r.kind = Kind::View;
            r.id = "view:" + v.id;
            r.title = v.name;
            r.detail = "Sidebar";
            r.keywords = v.query;
            r.source = source++;
            rows.push_back(std::move(r));
        }
        for (const auto& sp : app.spaces) {
            if (sp.name.empty()) continue;
            Row r;
            r.kind = Kind::Space;
            r.id = "space:" + sp.id;
            r.title = sp.name;
            r.keywords = "go to space switch jump";
            r.source = source++;
            rows.push_back(std::move(r));
        }
        std::optional<Row> start;
        {
            Row r;
            r.kind = Kind::NewSession;
            r.id = typed ? "start" : "new";
            r.title = typed ? "Start session: " + app.paletteQuery
                            : "New conversation";
            r.detail = typed ? "Hanabi" : "";
            r.source = -1;
            start = r;
        }
        std::optional<Row> link;
        if (const auto typedLink = typed_link(app.paletteQuery)) {
            Row r;
            r.kind = Kind::Link;
            const std::string name =
                std::string(1, typedLink->first) + typedLink->second;
            const std::string url =
                typedLink->first == 'D'
                    ? "https://www.internalfb.com/diff/" + name
                    : "https://www.internalfb.com/tasks/" + name;
            r.id = "link:" + url;
            r.title = "Open " + name;
            r.detail = url;
            r.source = -2;
            link = r;
        }
        return rank(std::move(rows), app.paletteQuery, start, link);
    }

    static void run(const hanabi::palette::Row& row, AppComponent& app,
                    LayoutComponent* layout) {
        const std::string id = row.id;
        const std::string query = app.paletteQuery;
        close(app);  // the panel closes before the action runs
        const auto after = [&](const char* prefix) -> std::string {
            return id.rfind(prefix, 0) == 0 ? id.substr(std::string(prefix).size()) : "";
        };
        if (id == "new") {
            app.requestNewThread = true;
        } else if (id == "start") {
            api::OutgoingMessage message;
            message.text = query;
            message.target = app.current_composer_target();
            message.target.session_id.clear();
            message.target.draft_key = "__kickoff__";
            app.welcomeSeed = query;  // the durable draft, if create fails
            app.request_kickoff(std::move(message));
        } else if (const auto v = after("cmd:"); !v.empty()) {
            ecs::commands::dispatch(
                static_cast<hanabi::shortcuts::Command>(std::stoi(v)), app, layout);
        } else if (const auto v = after("settings-pane:"); !v.empty()) {
            app.settingsPane = v;
            Settings::get().set_settings_pane(v);
            app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
            app.requestOpenTabKeep = true;
        } else if (const auto v = after("settings-row:"); !v.empty()) {
            const std::size_t cut = v.find('|');
            app.settingsPane = v.substr(0, cut);
            Settings::get().set_settings_pane(app.settingsPane);
            app.settingsRevealRow = cut == std::string::npos ? "" : v.substr(cut + 1);
            app.settingsRevealFrames = 90;
            app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
            app.requestOpenTabKeep = true;
        } else if (const auto v = after("view:"); !v.empty()) {
            const auto* view = Settings::get().saved_views().find(v);
            if (view != nullptr && view->builtIn) {
                if (v == "settings") {
                    app.requestOpenTab =
                        model::surface_tab_id(model::Surface::Settings);
                    app.requestOpenTabKeep = true;
                } else {
                    app.sidebarPanel = v;
                    Settings::get().set_sidebar_panel(v);
                    app.savedViewId.clear();
                    Settings::get().set_selected_view("");
                }
            } else if (view != nullptr) {
                app.savedViewId = v;
                Settings::get().set_selected_view(v);
                app.searchQuery.clear();
            }
            if (layout != nullptr) layout->sidebarCollapsed = false;
        } else if (const auto v = after("space:"); !v.empty()) {
            // A saved view scoped to exactly this Space wins; otherwise
            // Home grouped by Space, only that section unfolded.
            for (const auto& saved : Settings::get().saved_views().shelves())
                if (!saved.builtIn &&
                    hanabi::sidebar_query::has_token(saved.query, "space:" + v)) {
                    app.savedViewId = saved.id;
                    Settings::get().set_selected_view(saved.id);
                    app.searchQuery.clear();
                    if (layout != nullptr) layout->sidebarCollapsed = false;
                    return;
                }
            app.sidebarPanel = "home";
            app.savedViewId.clear();
            app.searchQuery.clear();
            app.sidebarGroupingOverride = "space";
            app.collapsedFolders.clear();
            for (const auto& sp : app.spaces)
                if (sp.id != v) app.collapsedFolders.insert("space:" + sp.id);
            app.collapsedFolders.insert("personal");
            if (layout != nullptr) layout->sidebarCollapsed = false;
        } else if (const auto v = after("link:"); !v.empty()) {
            hanabi::links::open(v);
        } else {
            for (const char* prefix : {"tab:", "thread:", "child:"})
                if (const auto v = after(prefix); !v.empty()) {
                    app.requestOpenTab = v;
                    break;
                }
        }
    }

    bool wasOpen_ = false;
    bool centerPending_ = false;
    int focusFrames_ = 0;
    std::string cacheKey_;
    std::vector<hanabi::palette::Row> cache_;
};

}  // namespace ecs
