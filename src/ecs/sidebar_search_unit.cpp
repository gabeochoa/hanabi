// Search notes, suggestions and view sections.
//
// Split out of sidebar_rows_unit.cpp for build speed: the methods here
// are unchanged, and a one-line edit now recompiles this unit rather
// than every method the class draws with. docs/perf/BUILD_SPEED.md has
// the measurements.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)
#include "sidebar_system.h"
#include "../ui/act_on_press.h"

namespace ecs {

void SidebarSystem::render_hidden_machines(UIContext<InputAction>& ctx,
                                           Entity& parent, float panelW) {
    const auto& hidden = Settings::get().get_hidden_machines();
    if (hidden.empty()) return;
    const std::string label =
        hidden.size() == 1
            ? hidden.front() + " hidden on this Mac  \xc2\xb7  Show"
            : std::to_string(hidden.size()) +
                  " machines hidden on this Mac  \xc2\xb7  Show all";
    auto row = button(
        ctx, mk(parent, 898),
        ComponentConfig{}
            .with_label(label)
            .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(28)})
            .with_margin(Margin{.left = pixels(8)})
            .with_custom_background(theme::row_hover_wash())
            .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::CHROME_BODY)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(6.0f)
            .with_debug_name("sb_hidden_machines"));
    listContentY_ += 28.0f;
    if (row) Settings::get().clear_hidden_machines();
}

void SidebarSystem::render_search_notes(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app, float panelW) {
    const auto& parsed = buckets_.parsed_query();
    int at = 910;
    const auto line = [&](const std::string& text, theme::Color ink,
                          const char* dbg) {
        if (text.empty()) return;
        div(ctx, mk(parent, at++),
            ComponentConfig{}
                .with_label(text)
                .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(28)})
                .with_margin(Margin{.left = pixels(8)})
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Left)
                // The coverage note exists to admit what wasn't read;
                // ellipsizing it to "...conversations - othe..." threw
                // away exactly that admission (differential step 05).
                .with_text_overflow(TextOverflow::Wrap)
                .with_roundness(0.0f)
                .with_debug_name(dbg));
        listContentY_ += 28.0f;
    };
    line(parsed.ignored_line(), theme::attention_badge(), "sb_search_ignored");
    line(!app.searchIndexingLine.empty()
             ? app.searchIndexingLine
             : app.searchIndex.coverage_line(app.catalog_size()),
         theme::text_faint(), "sb_search_coverage");
    if (!buckets_.sections().empty() || !app.searchDrawnIds.empty()) {
        // The match count is a tally, so its digits take the code face.
        // The coverage and ignored lines above stay as they are: they're
        // sentences that wrap, built somewhere else, and splitting a
        // number out of one would stop it wrapping.
        const std::string count = std::to_string(app.searchDrawnIds.size());
        std::string words = app.searchDrawnIds.size() == 1 ? " match" : " matches";
        if (!parsed.filters.empty()) words += " \xc2\xb7 Clear filters";
        auto summary = div(ctx, mk(parent, at++),
            count_row(std::max(16.0f, panelW - 16.0f), 28.0f)
                .with_margin(Margin{.left = pixels(8)})
                .with_debug_name("sb_search_summary"));
        hanabi::a11y::set_name(summary.ent(), count + words,
                               hanabi::a11y::Role::None);
        numeric_text::render(ctx, summary.ent(), count + words, 28.0f,
                             theme::text_faint(), theme::type::CAPTION_PT);
        listContentY_ += 28.0f;
    }
}

int SidebarSystem::render_settings_matches(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float panelW) {
    if (!Settings::get().get_search_include_settings()) return 0;
    const auto& parsed = buckets_.parsed_query();
    if (parsed.text.empty()) return 0;
    namespace cat = hanabi::settings_catalog;
    int shown = 0;
    for (const cat::Hit& hit : cat::search(parsed.text)) {
        if (hit.row == nullptr || shown >= 5) continue;
        const std::string label = std::string(hit.title()) + "  \xc2\xb7  Settings \xe2\x80\xba " +
                                  cat::pane_info(hit.pane()).label;
        auto row = button(
            ctx, mk(parent, 920 + shown),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(28)})
                .with_margin(Margin{.left = pixels(8)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_debug_name("sb_settings_match_" + std::to_string(shown)));
        listContentY_ += 28.0f;
        if (row) {
            app.settingsPane = cat::pane_info(hit.pane()).slug;
            Settings::get().set_settings_pane(app.settingsPane);
            app.settingsRevealRow = hit.id();
            app.settingsRevealFrames = 90;
            app.requestOpenTab =
                model::surface_tab_id(model::Surface::Settings);
            app.requestOpenTabKeep = true;
        }
        ++shown;
    }
    return shown;
}

void SidebarSystem::drive_search_keyboard(UIContext<InputAction>& ctx, AppComponent& app) {
    if (!app.searchFieldFocused) return;
    const bool closed = app.searchSuggestionsClosedFor ==
                        std::optional<std::string>(app.searchQuery);
    const auto list = closed ? hanabi::search::SuggestionList{}
                             : current_suggestions(app);
    if (app.escape == EscapeIntent::SidebarSearch) {
        if (!list.rows.empty()) {
            app.searchSuggestionsClosedFor = app.searchQuery;
            app.searchSuggestionIndex = -1;
        } else if (!app.searchQuery.empty()) {
            app.searchQuery.clear();
            app.searchCursorId.clear();
            // Or the empty query's suggestions reopen and eat the
            // press that was meant to blur.
            app.searchSuggestionsClosedFor = app.searchQuery;
        } else {
            // FAKE, not ROOT: ROOT lets try_to_grab hand the caret
            // straight back to this field.
            ctx.set_focus(ctx.FAKE);
            app.searchFieldFocused = false;
        }
        return;
    }
    if (app.arrow == ArrowIntent::SidebarSearch) {
        if (!list.rows.empty()) {
            const int n = static_cast<int>(list.rows.size());
            if (app.searchSuggestionIndex < 0)
                app.searchSuggestionIndex = app.arrowDelta > 0 ? 0 : n - 1;
            else
                app.searchSuggestionIndex = std::clamp(
                    app.searchSuggestionIndex + app.arrowDelta, 0, n - 1);
        } else if (!app.searchDrawnIds.empty()) {
            const auto it = std::find(app.searchDrawnIds.begin(),
                                      app.searchDrawnIds.end(),
                                      app.searchCursorId);
            if (it == app.searchDrawnIds.end())
                app.searchCursorId = app.arrowDelta > 0
                                         ? app.searchDrawnIds.front()
                                         : app.searchDrawnIds.back();
            else {
                const long at = std::clamp<long>(
                    static_cast<long>(it - app.searchDrawnIds.begin()) +
                        app.arrowDelta,
                    0, static_cast<long>(app.searchDrawnIds.size()) - 1);
                app.searchCursorId = app.searchDrawnIds[static_cast<std::size_t>(at)];
            }
        }
        return;
    }
    const bool tab = hanabi::keys::pressed(hanabi::keys::kTab);
    const bool enter = app.activate == ActivateIntent::SidebarSearch;
    if (!list.rows.empty() && (tab || (enter && (list.values || app.searchSuggestionIndex >= 0)))) {
        const int at = std::clamp(app.searchSuggestionIndex, 0,
                                  static_cast<int>(list.rows.size()) - 1);
        app.searchQuery = list.rows[static_cast<std::size_t>(at)].query;
        app.searchSuggestionIndex = -1;
        app.searchSuggestionsClosedFor.reset();
        return;
    }
    if (enter && !app.searchDrawnIds.empty()) {
        const std::string id =
            std::find(app.searchDrawnIds.begin(), app.searchDrawnIds.end(),
                      app.searchCursorId) != app.searchDrawnIds.end()
                ? app.searchCursorId
                : app.searchDrawnIds.front();
        open_search_hit(app, id, buckets_.parsed_query(), app.searchQuery);
        ctx.set_focus(ctx.ROOT);
        app.searchFieldFocused = false;
    }
}

void SidebarSystem::render_search_suggestions(UIContext<InputAction>& ctx, Entity& uiRoot,
                               AppComponent& app,
                               const LayoutComponent::Rect& r) {
    // The keyboard runs even on an empty query: Escape's last step is
    // blurring the field it just cleared.
    drive_search_keyboard(ctx, app);
    if (!app.searchFieldFocused || app.bulk.selecting) return;
    if (app.searchSuggestionsClosedFor ==
        std::optional<std::string>(app.searchQuery))
        return;
    const auto list = current_suggestions(app);
    if (list.rows.empty()) return;
    const float w = std::max(220.0f, r.width - 16.0f);
    const float h = static_cast<float>(list.rows.size()) * 30.0f + 8.0f +
                    (list.history ? 58.0f : 0.0f);
    auto panel = div(
        ctx, mk(uiRoot, 8350),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(w), pixels(h)})
            .with_absolute_position()
            .with_translate(r.x + 8.0f, r.y + kSbTitlebarH + kSbSearchH + 2.0f)
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_padding(Padding{.top = pixels(4), .right = pixels(4),
                                  .bottom = pixels(4), .left = pixels(4)})
            .with_custom_background(theme::panel_bg())
            .with_border(theme::hairline_on(theme::panel_bg()), pixels(1.0f))
            .with_corner_radius(12.0f)
            .with_render_layer(12)
            .with_debug_name("sb_search_suggestions"));
    if (list.history)
        div(ctx, mk(panel.ent(), 20),
            ComponentConfig{}
                .with_label("Recent searches")
                .with_size(ComponentSize{pixels(w - 8.0f), pixels(28)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_render_layer(12)
                .with_debug_name("sb_search_history_head"));
    for (std::size_t i = 0; i < list.rows.size(); ++i) {
        const bool selected = static_cast<int>(i) == app.searchSuggestionIndex ||
                              (list.values && app.searchSuggestionIndex < 0 && i == 0);
        const std::string label = list.rows[i].detail.empty()
                                      ? list.rows[i].token
                                      : list.rows[i].token + "   " + list.rows[i].detail;
        auto row = button(
            ctx, mk(panel.ent(), 1 + static_cast<int>(i)),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(w - 8.0f), pixels(30)})
                .with_custom_background(selected ? theme::hover_over(theme::panel_bg())
                                                 : theme::Color{0, 0, 0, 0})
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_render_layer(12)
                .with_debug_name("sb_search_suggestion_" + std::to_string(i)));
        // In the listener, not from the return value: the press blurs
        // the field, so next frame this panel isn't drawn to read it
        // (ui/act_on_press.h). That dropped every suggestion click,
        // history included.
        hanabi::ui::act_on_press(
            row, [&app, query = list.rows[i].query] {
                app.searchQuery = query;
                app.searchSuggestionIndex = -1;
                app.searchSuggestionsClosedFor.reset();
                app.requestFocusSidebarSearch = true;
            });
    }
    if (list.history) {
        auto clear = button(
            ctx, mk(panel.ent(), 21),
            ComponentConfig{}
                .with_label("Clear history")
                .with_size(ComponentSize{pixels(w - 8.0f), pixels(30)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_render_layer(12)
                .with_debug_name("sb_search_history_clear"));
        hanabi::ui::act_on_press(clear, [&app] {
            Settings::get().clear_search_history();
            app.searchSuggestionIndex = -1;
            app.requestFocusSidebarSearch = true;
        });
    }
}

void SidebarSystem::render_view_sections(UIContext<InputAction>& ctx, Entity& parent,
                          AppComponent& app, float panelW) {
    hanabi::prof::Scope _p("sidebar.view_sections");
    if (!app.searchQuery.empty() || app.sidebarPanel != "home" ||
        !app.savedViewId.empty())
        return;
    const auto hooks = search_hooks(app);
    const auto& shelves = Settings::get().saved_views().shelves();
    if (!savedSectionKey_.matches(app.sessionCatalogRevision,
                                  hooks.revision, shelves)) {
        savedSections_.clear();
        savedCold_.clear();
        std::vector<const hanabi::views::SavedView*> views;
        for (const auto& v : shelves)
            if (!v.builtIn && !v.hidden &&
                (v.placement == "section" || v.placement == "both")) {
                views.push_back(&v);
                savedSections_.push_back({v.id, {}, 0});
            }
        const auto now = static_cast<std::int64_t>(std::time(nullptr));
        if (!views.empty()) {
            model::VisibilityRules machineRules;
            machineRules.hiddenMachines =
                Settings::get().get_hidden_machines();
            const auto take = [&](const api::SessionSummary* row) {
                if (model::hidden_by_machine(*row, machineRules)) return;
                auto facts = model::search_facts(*row);
                if (hooks.enrich) hooks.enrich(*row, facts);
                for (std::size_t i = 0; i < views.size(); ++i) {
                    if (!hanabi::views::keeps(*views[i], *row, facts, now))
                        continue;
                    if (facts.unread) ++savedSections_[i].unread;
                    savedSections_[i].rows.push_back(row);
                }
            };
            for (const auto& row : app.sessions) take(&row);
            if (std::any_of(views.begin(), views.end(), [](const auto* v) {
                    return v->scope == hanabi::views::Scope::Archived ||
                           v->scope == hanabi::views::Scope::Spaces;
                })) {
                // Judged on the probe, hydrated only where a section
                // actually took it.
                const auto cold = cold_rows(app, 0);
                cold.scanProbes([&](const api::catalog_packed::Probe& row) {
                    if (model::hidden_by_machine(row, machineRules)) return;
                    auto facts = model::search_facts(row);
                    if (hooks.enrichProbe) hooks.enrichProbe(row, facts);
                    std::vector<std::size_t> kept;
                    for (std::size_t i = 0; i < views.size(); ++i)
                        if (hanabi::views::keeps(*views[i], row, facts, now))
                            kept.push_back(i);
                    if (kept.empty()) return;
                    auto held = cold.hydrate(row.id, false);
                    if (!held) return;
                    savedCold_.push_back(std::move(*held));
                    for (const std::size_t i : kept) {
                        if (facts.unread) ++savedSections_[i].unread;
                        savedSections_[i].rows.push_back(&savedCold_.back());
                    }
                });
            }
        }
        for (auto& answer : savedSections_)
            std::sort(answer.rows.begin(), answer.rows.end(),
                      [](const api::SessionSummary* a,
                         const api::SessionSummary* b) {
                          return a->updated_at > b->updated_at;
                      });
        savedSectionKey_.store(app.sessionCatalogRevision, hooks.revision,
                               shelves);
    }
    int base = 950;
    for (const auto& v : shelves) {
        const auto answer = std::find_if(
            savedSections_.begin(), savedSections_.end(),
            [&](const SavedSectionAnswer& a) { return a.id == v.id; });
        if (answer == savedSections_.end()) continue;
        const auto& rows = answer->rows;
        const int unread = answer->unread;
        const int tally = v.badge == "unread" ? unread
                          : v.badge == "total" ? static_cast<int>(rows.size()) : 0;
        {
            const std::string title = fmtutil::to_upper(v.name);
            const std::string count = tally > 0 ? std::to_string(tally) : "";
            auto titleRow = div(ctx, mk(parent, base++),
                count_row(std::max(16.0f, panelW - 16.0f), 26.0f)
                    .with_margin(Margin{.left = pixels(8), .top = pixels(6)})
                    .with_debug_name("sb_view_section_" + v.id));
            hanabi::a11y::set_name(
                titleRow.ent(),
                title + (count.empty() ? "" : " (" + count + ")"),
                hanabi::a11y::Role::Heading);
            render_section_title(
                ctx, titleRow.ent(), title,
                count.empty() ? "" : " (" + count + ")",
                std::max(16.0f, panelW - 16.0f), 26.0f,
                theme::text_secondary());
        }
        listContentY_ += 32.0f;
        if (rows.empty()) {
            div(ctx, mk(parent, base++),
                ComponentConfig{}
                    .with_label("Nothing matches this view yet.")
                    .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(28)})
                    .with_margin(Margin{.left = pixels(8)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Wrap)
                    .with_debug_name("sb_view_section_empty_" + v.id));
            listContentY_ += 28.0f;
        }
        const std::string key = "view:" + v.id;
        const bool all = sectionPages_[key] > 1;
        const std::size_t cap = all ? rows.size() : std::min<std::size_t>(rows.size(), 8);
        for (std::size_t i = 0; i < cap; ++i) {
            ComponentConfig rowCfg = hanabi::ui::built_config(ComponentConfig{}
                    .with_label(rows[i]->title)
                    .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(25)})
                    .with_margin(Margin{.left = pixels(8)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::row_hover_wash())
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::LIST_ROW)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_debug_name("sb_view_section_row_" + rows[i]->id));
            hanabi::title_emoji::apply(rowCfg, rows[i]->title,
                                       theme::text_primary());
            auto b = button(ctx, mk(parent, base++), rowCfg);
            listContentY_ += 25.0f;
            if (b) app.requestOpenTab = rows[i]->id;
        }
        if (rows.size() > 8) {
            const std::string count = std::to_string(rows.size() - 8);
            auto b = button(ctx, mk(parent, base++),
                count_row(150.0f, 24.0f)
                    .with_margin(Margin{.left = pixels(8)})
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_debug_name("sb_view_section_more_" + v.id));
            hanabi::a11y::set_name(b.ent(),
                                   all ? "Show less"
                                       : "Show " + count + " more");
            // A control label, where the section expander above is a
            // list row and keeps the row's size.
            numeric_text::render(
                ctx, b.ent(), all ? "Show less" : "Show " + count + " more",
                24.0f, theme::text_secondary(), theme::type::DESIGN_BUTTON_PT,
                false, afterhours::colors::FontWeight::Medium);
            listContentY_ += 24.0f;
            if (b) sectionPages_[key] = all ? 1 : 2;
        }
        base += 40;
    }
}

void SidebarSystem::render_snippet(UIContext<InputAction>& ctx, Entity& parent,
                    const std::string& text, const std::string&,
                    float panelW) {
    const float indent = 17.0f;
    const std::string chip =
        snippet_ ? std::string(hanabi::search::line_chip(snippet_->kind)) : "";
    const std::string more = snippet_ ? snippet_->more_line() : "";
    std::string shown = text;
    if (!more.empty()) shown += "  \xc2\xb7  " + more;
    float x = indent;
    auto line = div(ctx, mk(parent, 4),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kSnippetH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("sb_snippet_line"));
    if (!chip.empty()) {
        div(ctx, mk(line.ent(), 3),
            ComponentConfig{}
                .with_label(chip)
                .with_size(ComponentSize{pixels(46), pixels(14)})
                .with_margin(Margin{.left = pixels(indent)})
                .with_custom_background(theme::row_hover_wash())
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Center)
                .with_corner_radius(4.0f)
                .with_debug_name("sb_snippet_chip"));
        x += 50.0f;
    }
    float w = panelW - x - 12.0f;
    if (w < 40.0f) w = 40.0f;
    const auto ep = mk(line.ent(), 2);
    auto& sd = ep.first.get().addComponentIfMissing<ecs::LineDrawState>();
    sd.text = shown;
    sd.query.clear();
    for (const std::string& term : buckets_.parsed_query().terms) {
        if (!sd.query.empty()) sd.query += '\x1f';
        sd.query += term;
    }
    ecs::LineDrawState* sdp = &sd;
    div(ctx, ep,
        ComponentConfig{}
            .with_label(shown)
            .with_size(ComponentSize{pixels(w), pixels(kSnippetH)})
            .with_margin(Margin{.left = pixels(chip.empty() ? indent : 4.0f)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_faint())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_on_draw_bg([sdp](RectangleType r) {
                std::size_t at = 0;
                while (at < sdp->query.size()) {
                    const std::size_t cut = sdp->query.find('\x1f', at);
                    hanabi::snippet_highlight::draw(
                        r, sdp->text,
                        sdp->query.substr(at, cut == std::string::npos
                                                  ? cut
                                                  : cut - at),
                        theme::type::SM);
                    if (cut == std::string::npos) break;
                    at = cut + 1;
                }
            })
            .with_debug_name("sb_snippet"));
}


}  // namespace ecs
