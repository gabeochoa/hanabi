#pragma once

// The custom view editor: a builder beside a live preview, where the
// query text is the one state. Chips and filter rows are a view of that
// text and never separate state, so removing a row, tapping a chip and
// typing in "As a search" are the same edit seen three ways -- which is
// what one grammar buys. Free text and rejected tokens become read-only
// rows with an x, because nothing typed should vanish from the editor.

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

#include "../settings.h"
#include "../ui/edged_field.h"
#include "../ui/overlay_lifecycle.h"
#include "../ui/saved_views.h"
#include "../ui/secondary_surface.h"
#include "components.h"
#include "keyboard_focus.h"
#include "search_hooks.h"
#include "thread_model.h"
#include "ui_imports.h"

namespace ecs {

inline void open_view_editor(AppComponent& app, const std::string& id = "") {
    AppComponent::ViewEditor ed;
    ed.open = true;
    ed.focusFrames = 3;
    ed.id = id;
    if (const auto* v = Settings::get().saved_views().find(id); v != nullptr) {
        ed.name = v->name;
        ed.nameTouched = true;
        ed.query = v->query;
        ed.glyph = v->glyph.empty() ? "filter" : v->glyph;
        ed.placement = v->placement;
        ed.badge = v->badge;
        ed.sort = v->sort.value_or("");
        ed.grouping = v->grouping.value_or("");
        ed.needsYouFirst = v->needsYouFirst.value_or(false);
        ed.alsoFilters = v->alsoFiltersSidebar;
    } else {
        ed.query = app.searchQuery;
        ed.name = hanabi::views::auto_name(
            ed.query, static_cast<std::int64_t>(std::time(nullptr)));
    }
    app.viewEditor = std::move(ed);
}

struct ViewEditorSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        if (!app || !app->viewEditor.open) return;
        AppComponent::ViewEditor& ed = app->viewEditor;
        if (app->escape == EscapeIntent::CloseRename) {
            ed.open = false;
            return;
        }
        Entity& uiRoot = ui_imm::getUIRootEntity();
        const float sw = hanabi::viewport::width();
        const float sh = hanabi::viewport::height();
        const float w = std::min(780.0f, sw - 32.0f);
        const float h = std::min(520.0f, sh - 32.0f);
        const auto rect = hanabi::surface::centered(sw, sh, w, h);
        auto backdrop = button(ctx, mk(uiRoot, 8450),
                               hanabi::surface::scrim(sw, sh, 12)
                                   .with_debug_name("view_editor_backdrop"));
        if (hanabi::overlay::dismisses(static_cast<bool>(backdrop),
                                       ctx.mouse.pos.x, ctx.mouse.pos.y, rect)) {
            ed.open = false;
            return;
        }
        auto panel = div(ctx, mk(uiRoot, 8460),
                         hanabi::surface::sheet(rect, 13)
                             .with_debug_name("view_editor"));
        auto cols = div(ctx, mk(panel.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w - 48.0f), pixels(h - 90.0f)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_debug_name("view_editor_cols"));
        const float builderW = std::min(440.0f, w - 340.0f);
        auto builder = div(ctx, mk(cols.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(builderW), pixels(h - 90.0f)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_overflow(Overflow::Scroll, Axis::Y)
                .with_transparent_bg()
                .with_debug_name("view_editor_builder"));

        const auto parsed = hanabi::sidebar_query::parse(
            ed.query, static_cast<std::int64_t>(std::time(nullptr)),
            hanabi::sidebar_query::Availability::in_this_client());
        int id = 1;
        const auto label = [&](Entity& parent, const std::string& text, float size,
                               theme::Color ink, const char* dbg, float height = 22.0f) {
            div(ctx, mk(parent, id++),
                ComponentConfig{}
                    .with_label(text)
                    .with_size(ComponentSize{percent(1.0f), pixels(height)})
                    .with_transparent_bg()
                    .with_custom_text_color(ink)
                    .with_font_size(size)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_render_layer(13)
                    .with_debug_name(dbg));
        };
        label(builder.ent(), ed.id.empty() ? "New view" : "Edit view",
              theme::type::LG, theme::text_primary(), "view_editor_title", 28);
        label(builder.ent(), ed.nameTouched ? "Name" : "Name  auto",
              theme::type::CAPTION, theme::text_faint(), "view_editor_name_label", 16);
        const std::string nameWas = ed.name;
        auto nameField = hanabi::ui::edged_text_input(
            ctx, mk(builder.ent(), id++), ed.name,
            hanabi::surface::field(builderW - 8.0f, 13), "view_editor_name",
            theme::type::BODY);
        if (ed.focusFrames > 0) {
            --ed.focusFrames;
            ctx.set_focus(focusable_field(nameField.ent()));
        }
        if (ed.name != nameWas) ed.nameTouched = true;
        label(builder.ent(), "Filters", theme::type::CAPTION, theme::text_faint(),
              "view_editor_filters_label", 20);
        if (parsed.filters.empty() && parsed.text.empty() && parsed.ignored.empty())
            label(builder.ent(),
                  "No filters yet: every conversation matches. Add one below or "
                  "type a search.",
                  theme::type::SM, theme::text_faint(), "view_editor_no_filters", 36);
        const auto remove_token = [&](const std::string& raw) {
            std::string out;
            for (const std::string& word : hanabi::sidebar_query::lex_words(ed.query)) {
                if (word == raw) continue;
                if (!out.empty()) out += ' ';
                out += word;
            }
            ed.query = out;
        };
        for (const auto& f : parsed.filters) {
            std::string row = f.op + "  " +
                              (f.negated ? (f.values.size() > 1 ? "None of" : "Is not")
                                         : (f.values.size() > 1 ? "Any of" : "Is")) +
                              "  ";
            for (std::size_t i = 0; i < f.values.size(); ++i)
                row += (i ? ", " : "") + f.values[i];
            auto b = button(ctx, mk(builder.ent(), id++),
                ComponentConfig{}
                    .with_label(row + "     \xc3\x97")
                    .with_size(ComponentSize{pixels(builderW - 8.0f), pixels(28)})
                    .with_margin(Margin{.top = pixels(3)})
                    .with_custom_background(theme::panel_bg_2())
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_render_layer(13)
                    .with_debug_name("view_editor_filter_row"));
            if (b) remove_token(f.raw);
        }
        for (const std::string& raw : parsed.ignored) {
            auto b = button(ctx, mk(builder.ent(), id++),
                ComponentConfig{}
                    .with_label(raw + "  (ignored here)     \xc3\x97")
                    .with_size(ComponentSize{pixels(builderW - 8.0f), pixels(28)})
                    .with_margin(Margin{.top = pixels(3)})
                    .with_custom_background(theme::panel_bg_2())
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_render_layer(13)
                    .with_debug_name("view_editor_ignored_row"));
            if (b) remove_token(raw);
        }
        // Chips write tokens; a date pick replaces the date facet, the
        // rest accumulate.
        auto chips = div(ctx, mk(builder.ent(), id++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(builderW), pixels(64)})
                .with_margin(Margin{.top = pixels(8)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::Wrap)
                .with_transparent_bg()
                .with_debug_name("view_editor_chips"));
        int chipId = 1;
        for (const char* token : {"within:7d", "within:30d", "has:link",
                                  "has:diff", "is:unread", "is:running",
                                  "is:needs-me", "is:pinned"}) {
            const bool on = hanabi::sidebar_query::has_token(ed.query, token);
            auto b = button(ctx, mk(chips.ent(), chipId++),
                ComponentConfig{}
                    .with_label(token)
                    .with_size(ComponentSize{pixels(96), pixels(24)})
                    .with_margin(Margin{.right = pixels(6), .bottom = pixels(6)})
                    .with_custom_background(on ? theme::accent_fill()
                                               : theme::Color{0, 0, 0, 0})
                    .with_border(theme::hairline_on(theme::panel_bg()), pixels(1.0f))
                    .with_custom_text_color(on ? theme::on_fill(theme::accent_fill())
                                               : theme::text_secondary())
                    .with_font_size(theme::type::CAPTION)
                    .with_alignment(TextAlignment::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_render_layer(13)
                    .with_debug_name(std::string("view_editor_chip_") + token));
            if (b) {
                if (std::string(token).rfind("within:", 0) == 0 && !on) {
                    std::string kept;
                    for (const auto& word : hanabi::sidebar_query::lex_words(ed.query))
                        if (hanabi::sidebar_query::lowered_str(word).rfind("within:", 0) != 0)
                            kept += (kept.empty() ? "" : " ") + word;
                    ed.query = kept;
                }
                ed.query = hanabi::sidebar_query::toggled_token(ed.query, token);
                if (!ed.nameTouched)
                    ed.name = hanabi::views::auto_name(
                        ed.query, static_cast<std::int64_t>(std::time(nullptr)));
            }
        }
        // A stable id for the query field: filter rows above it come and go
        // as you type, and a sequential id handed the field a new identity
        // (and lost the caret) on the first token.
        label(builder.ent(), "As a search", theme::type::CAPTION,
              theme::text_faint(), "view_editor_search_label", 16);
        hanabi::ui::edged_text_input(
            ctx, mk(builder.ent(), 900), ed.query,
            hanabi::surface::field(builderW - 8.0f, 13), "view_editor_query",
            theme::type::SM, "is:unread within:7d");
        if (!ed.nameTouched && !ed.query.empty())
            ed.name = hanabi::views::auto_name(
                ed.query, static_cast<std::int64_t>(std::time(nullptr)));
        const auto cycle = [&](const std::string& name, std::string& value,
                               const std::vector<std::string>& options,
                               const char* dbg) {
            auto b = button(ctx, mk(builder.ent(), id++),
                ComponentConfig{}
                    .with_label(name + ": " + (value.empty() ? "Sidebar's order" : value))
                    .with_size(ComponentSize{pixels(builderW - 8.0f), pixels(28)})
                    .with_margin(Margin{.top = pixels(4)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_render_layer(13)
                    .with_debug_name(dbg));
            if (b) {
                const auto it = std::find(options.begin(), options.end(), value);
                value = it == options.end() || it + 1 == options.end()
                            ? options.front() : *(it + 1);
            }
        };
        cycle("Show in", ed.placement, {"views", "section", "both"},
              "view_editor_placement");
        cycle("Badge", ed.badge, {"off", "unread", "total"}, "view_editor_badge");
        cycle("Sort", ed.sort, {"", "activity", "oldest", "newest"},
              "view_editor_sort");
        cycle("Group by", ed.grouping,
              {"", "status", "space", "folder", "origin", "node", "flat"},
              "view_editor_grouping");
        {
            auto b = button(ctx, mk(builder.ent(), id++),
                ComponentConfig{}
                    .with_label(std::string("Also filter sidebar: ") +
                                (ed.alsoFilters ? "on" : "off"))
                    .with_size(ComponentSize{pixels(builderW - 8.0f), pixels(28)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_render_layer(13)
                    .with_debug_name("view_editor_also"));
            if (b) ed.alsoFilters = !ed.alsoFilters;
        }
        if (!ed.error.empty())
            label(builder.ent(), ed.error, theme::type::SM, theme::destructive(),
                  "view_editor_error", 20);

        // The preview counts through the same keeps() the sidebar uses.
        auto preview = div(ctx, mk(cols.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(280), pixels(h - 90.0f)})
                .with_margin(Margin{.left = pixels(16)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_debug_name("view_editor_preview"));
        hanabi::views::SavedView probe;
        probe.query = ed.query;
        probe.schema = 2;
        std::vector<const api::SessionSummary*> matches;
        const auto hooks = search_hooks(*app);
        for (const auto& s : app->sessions) {
            auto facts = model::search_facts(s);
            if (hooks.enrich) hooks.enrich(s, facts);
            if (hanabi::views::keeps(probe, s, facts,
                                     static_cast<std::int64_t>(std::time(nullptr))))
                matches.push_back(&s);
        }
        int pid = 1;
        const auto plabel = [&](const std::string& text, float size,
                                theme::Color ink, const char* dbg) {
            div(ctx, mk(preview.ent(), pid++),
                ComponentConfig{}
                    .with_label(text)
                    .with_size(ComponentSize{pixels(280), pixels(22)})
                    .with_transparent_bg()
                    .with_custom_text_color(ink)
                    .with_font_size(size)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_render_layer(13)
                    .with_debug_name(dbg));
        };
        plabel("Preview", theme::type::CAPTION, theme::text_faint(),
               "view_editor_preview_label");
        plabel(matches.size() == 1 ? "1 match"
                                   : std::to_string(matches.size()) + " matches",
               theme::type::BODY, theme::text_primary(), "view_editor_count");
        plabel("updates live", theme::type::CAPTION, theme::text_faint(),
               "view_editor_live");
        for (std::size_t i = 0; i < matches.size() && i < 8; ++i)
            plabel(matches[i]->title, theme::type::SM, theme::text_secondary(),
                   "view_editor_preview_row");

        auto actions = div(ctx, mk(panel.ent(), 3),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(48)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_debug_name("view_editor_actions"));
        auto cancel = button(ctx, mk(actions.ent(), 1),
            hanabi::surface::action_button(92.0f, false, 13)
                .with_label("Cancel")
                .with_margin(Margin{.right = pixels(8)})
                .with_justify_content(JustifyContent::Center)
                .with_debug_name("view_editor_cancel"));
        if (cancel) {
            ed.open = false;
            return;
        }
        auto save = button(ctx, mk(actions.ent(), 2),
            hanabi::surface::action_button(120.0f, true, 13)
                .with_label(ed.id.empty() ? "Create view" : "Save")
                .with_justify_content(JustifyContent::Center)
                .with_debug_name("view_editor_save"));
        if (save) {
            auto& store = Settings::get().saved_views_mut();
            hanabi::views::SavedView v;
            if (const auto* old = store.find(ed.id); old != nullptr) v = *old;
            else {
                const auto* current = app->savedViewId.empty()
                                          ? store.find(app->sidebarPanel)
                                          : store.find(app->savedViewId);
                v = hanabi::views::make_from(
                    current != nullptr ? *current : store.resolve(std::nullopt),
                    app->currentWorkspace, "", ed.name);
            }
            v.name = hanabi::views::trimmed(ed.name);
            v.query = hanabi::views::trimmed(ed.query);
            v.schema = 2;
            v.glyph = ed.glyph;
            v.placement = ed.placement;
            v.badge = ed.badge;
            v.alsoFiltersSidebar = ed.alsoFilters;
            v.needsYouFirst = ed.needsYouFirst;
            v.sort = ed.sort.empty() ? std::nullopt
                                     : std::optional<std::string>(ed.sort);
            v.grouping = ed.grouping.empty()
                             ? std::nullopt
                             : std::optional<std::string>(ed.grouping);
            const bool ok = ed.id.empty() ? store.add(v) : store.update(v);
            if (!ok) {
                ed.error = "That name cannot be used.";
                return;
            }
            Settings::get().save_views();
            app->savedViewId = v.id;
            Settings::get().set_selected_view(v.id);
            app->searchQuery.clear();
            ed.open = false;
        }
    }
};

}  // namespace ecs
