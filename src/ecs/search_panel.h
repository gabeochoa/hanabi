#pragma once

// ---------------------------------------------------------------------------
// The search panel tab, replacing the Cmd+Shift+F modal outright.
//
// The modal was six rows of plain substring with no total and no way to see
// the rest, and 1-1 deletes it rather than rebuilding it. This is a tab
// keyed by the query it was opened with: editing changes a draft rather
// than the tab's identity, so restoring the tab brings the original query
// back. It reads the one grammar and the one message index the sidebar
// reads, searches Home then Archived and dedupes first-wins (so archived
// sessions are found even while the sidebar's Include archived is off),
// and groups Sessions before Messages with one session in one group.
//
// Chats are not a group here because this client has no chats; a row or a
// switcher segment for a corpus that does not exist would lie. The funnel
// writes the same tokens the field reads, and its caption is the broadest
// operator help in the app, the way the reference has it.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <set>
#include <string>
#include <vector>

#include "../settings.h"
#include "../ui/edged_field.h"
#include "../ui/icons.h"
#include "../ui/secondary_surface.h"
#include "catalog_board_ui.h"
#include "components.h"
#include "search_hooks.h"
#include "sidebar_buckets.h"
#include "surface_tabs.h"
#include "ui_imports.h"

namespace ecs {

inline void render_search_panel(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, const std::string& tabId,
                                float paneW, float paneH) {
    const auto ref = model::surface_ref_of(tabId);
    const std::string opened = ref ? ref->payload : "";
    AppComponent::SearchPanel& st = app.searchPanels[tabId];
    if (!st.seeded) {
        st.draft = opened;
        st.seeded = true;
    }
    drive_search_index(app);
    const bool live = Settings::get().get_search_panel_live();
    const float colW = std::max(40.0f, std::min(paneW - 32.0f, 760.0f));
    auto wrap = div(ctx, mk(parent, 84),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(paneH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_padding(Padding{.top = pixels(16), .right = pixels(16),
                                  .bottom = pixels(12), .left = pixels(16)})
            .with_custom_background(theme::panel_bg())
            .with_roundness(0.0f)
            .with_debug_name("search_panel"));

    // The field, then the controls that answer to it.
    // Controls wrap under the field rather than running off a narrow
    // pane. The height follows the rows the wrap will make: five
    // 70pt controls, plus the field's own row when they can't share it.
    const float fieldW = colW >= 560.0f
                             ? std::max(160.0f, colW - 390.0f)
                             : std::max(24.0f, colW - 20.0f);
    const int perRow = std::max(1, static_cast<int>(colW / 70.0f));
    const int controlRows =
        colW >= 560.0f ? 1 : 1 + (5 + perRow - 1) / perRow;
    auto head = div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW), pixels(controlRows == 1 ? 32.0f : 38.0f + 30.0f * (controlRows - 1))})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::Wrap)
            .with_align_items(controlRows == 1 ? AlignItems::Center
                                                : AlignItems::FlexStart)
            .with_transparent_bg()
            .with_debug_name("search_panel_head"));
    div(ctx, mk(head.ent(), 1),
        ComponentConfig{}
            .with_label(" ")
            .with_size(ComponentSize{pixels(20), pixels(32)})
            .with_transparent_bg()
            .with_on_draw_fg([](RectangleType rc) {
                hanabi::icons::draw_at("search", rc.x + rc.width * 0.5f,
                                       rc.y + rc.height * 0.5f, 13.0f,
                                       theme::text_secondary());
            })
            .with_debug_name("search_panel_icon"));
    const std::string draftWas = st.draft;
    hanabi::ui::edged_text_input(
        ctx, mk(head.ent(), 2), st.draft,
        hanabi::surface::field(fieldW, 3),
        "search_panel_input", theme::type::INPUT, "Search");
    if (st.draft != draftWas) {
        st.frozenFor.clear();
        st.showAllSessions = st.showAllMessages = false;
    }
    int slot = 3;
    const auto control = [&](const std::string& label, bool on, const char* dbg) {
        auto b = button(
            ctx, mk(head.ent(), slot++),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(64), pixels(26)})
                .with_margin(Margin{.left = pixels(6)})
                .with_custom_background(on ? theme::hover_over(theme::panel_bg())
                                           : theme::Color{0, 0, 0, 0})
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                .with_custom_text_color(on ? theme::text_primary()
                                           : theme::text_secondary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_debug_name(dbg));
        return static_cast<bool>(b);
    };
    if (control("Filter", st.funnelOpen, "search_panel_funnel"))
        st.funnelOpen = !st.funnelOpen;
    if (control("Save", false, "search_panel_save")) {
        app.searchQuery = st.draft;
        app.renameSessionId = model::kSaveViewPrompt;
        app.renameDraft = st.draft.empty() ? "Filter" : st.draft;
        app.renameError.clear();
        app.renameOpen = true;
    }
    if (control("Refresh", false, "search_panel_refresh")) st.frozenFor.clear();
    if (control("Live", live, "search_panel_live")) {
        Settings::get().set_search_panel_live(!live);
        st.frozenFor.clear();  // frozen anew when Live goes off
    }
    if (control(st.recent ? "Recent" : "Relevance", st.recent,
                "search_panel_sort"))
        st.recent = !st.recent;

    if (st.funnelOpen) {
        div(ctx, mk(wrap.ent(), 5),
            ComponentConfig{}
                .with_label("Filter by date, attachment, state or tag. Use - to "
                            "exclude and commas for any of; quote a value to "
                            "keep a comma")
                .with_size(ComponentSize{pixels(colW), pixels(20)})
                .with_margin(Margin{.top = pixels(6)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("search_panel_funnel_help"));
        auto chips = div(ctx, mk(wrap.ent(), 6),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(colW), pixels(30)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_debug_name("search_panel_funnel_chips"));
        int at = 1;
        for (const char* token : {"within:7d", "has:link", "has:diff",
                                  "is:unread", "is:running", "is:needs-me",
                                  "in:Recents", "origin:web"}) {
            const bool on = hanabi::sidebar_query::has_token(st.draft, token);
            auto b = button(
                ctx, mk(chips.ent(), at++),
                ComponentConfig{}
                    .with_label(token)
                    .with_size(ComponentSize{pixels(86), pixels(24)})
                    .with_margin(Margin{.right = pixels(6)})
                    .with_custom_background(on ? theme::hover_over(theme::panel_bg())
                                               : theme::Color{0, 0, 0, 0})
                    .with_border(theme::hairline_on(theme::panel_bg()), pixels(1.0f))
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::CAPTION)
                    .with_alignment(TextAlignment::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_debug_name(std::string("search_panel_chip_") + token));
            if (b) {
                st.draft = hanabi::sidebar_query::toggled_token(st.draft, token);
                st.frozenFor.clear();
            }
        }
    }

    const auto parsed = hanabi::sidebar_query::parse(
        st.draft, static_cast<std::int64_t>(std::time(nullptr)),
        hanabi::sidebar_query::Availability::in_this_client());
    if (!parsed.ignored.empty())
        div(ctx, mk(wrap.ent(), 7),
            ComponentConfig{}
                .with_label(parsed.ignored_line())
                .with_size(ComponentSize{pixels(colW), pixels(20)})
                .with_transparent_bg()
                .with_custom_text_color(theme::attention_badge())
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("search_panel_ignored"));

    if (st.draft.find_first_not_of(" \t") == std::string::npos) {
        div(ctx, mk(wrap.ent(), 8),
            ComponentConfig{}
                .with_label("Search sessions and messages")
                .with_size(ComponentSize{pixels(colW), pixels(28)})
                .with_margin(Margin{.top = pixels(24)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::LG)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("search_panel_empty"));
        auto hints = div(ctx, mk(wrap.ent(), 9),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(colW), pixels(30)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_debug_name("search_panel_hints"));
        int at = 1;
        for (const char* token : {"is:unread", "has:link", "within:7d"}) {
            auto b = button(
                ctx, mk(hints.ent(), at++),
                ComponentConfig{}
                    .with_label(token)
                    .with_size(ComponentSize{pixels(90), pixels(24)})
                    .with_margin(Margin{.right = pixels(6)})
                    .with_transparent_bg()
                    .with_border(theme::hairline_on(theme::panel_bg()), pixels(1.0f))
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::CAPTION)
                    .with_alignment(TextAlignment::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_debug_name(std::string("search_panel_hint_") + token));
            if (b) st.draft = token;
        }
        return;
    }

    // Home then Archived, deduped first-wins, through the same carve.
    std::vector<const api::SessionSummary*> hits;
    const std::string hitsKey =
        st.draft + "\x1f" + std::to_string(app.sessionCatalogRevision) + ":" +
        std::to_string(app.subagentCatalogRevision) + ":" +
        std::to_string(app.searchIndex.index.version()) + ":" +
        std::to_string(app.spacesRevision) + ":" +
        Settings::get().get_session_grouping();
    if (st.hitsKey == hitsKey) {
        for (const std::string& id : st.hitIds)
            if (const auto* row = app.find_summary(id)) hits.push_back(row);
    } else {
        std::set<std::string> seen;
        for (const char* shelf : {"home", "archived"}) {
            model::ListOptions options;
            options.shelf = shelf;
            options.grouping = model::grouping_from(
                Settings::get().get_session_grouping());
            options.visibility.showHidden =
                Settings::get().get_show_hidden_sessions();
            options.visibility.hidePattern =
                Settings::get().get_hide_sessions_matching();
            options.searchContent = Settings::get().get_search_content();
            options.includeSubagents =
                Settings::get().get_search_include_subagents();
            options.includeArchived = true;
            for (const auto& sp : app.spaces)
                options.spaceKeys.push_back("space:" + sp.id);
            model::SidebarBuckets buckets;
            auto cold = cold_rows(app, 0);
            buckets.rebuild(app.sessionCatalogRevision, app.sessions, st.draft,
                            options, search_hooks(app), {}, {},
                            &app.subagentSessions, &cold);
            for (const auto& section : buckets.sections())
                for (const auto* row : section.members)
                    if (seen.insert(row->id).second)
                        // The carve's cold rows die with the carve; the
                        // app's hydrated cache is what outlives it.
                        if (const auto* held = app.find_summary(row->id))
                            hits.push_back(held);
        }
        st.hitsKey = hitsKey;
        st.hitIds.clear();
        for (const auto* row : hits) st.hitIds.push_back(row->id);
    }
    // Frozen means the candidates are a snapshot: derived on appear, again
    // when the draft changes or refresh is pressed, frozen anew when Live
    // goes off. Grouping and snippets still read current stores.
    if (!live) {
        if (st.frozenFor != st.draft) {
            st.frozenFor = st.draft;
            st.frozenIds.clear();
            for (const auto* row : hits) st.frozenIds.push_back(row->id);
        } else {
            const std::set<std::string> keep(st.frozenIds.begin(), st.frozenIds.end());
            std::erase_if(hits, [&](const api::SessionSummary* r) {
                return !keep.count(r->id);
            });
        }
    }
    std::vector<const api::SessionSummary*> sessions, messages;
    for (const auto* row : hits) {
        // A title substring hit is a Session; any other session hit is a
        // Message. One session gets one group.
        const bool title =
            !parsed.text.empty() &&
            hanabi::search::find_ci(
                row->title, hanabi::sidebar_query::lowered_str(parsed.text)) !=
                std::string_view::npos;
        (title || parsed.text.empty() ? sessions : messages).push_back(row);
    }
    if (st.recent)
        for (auto* group : {&sessions, &messages})
            std::stable_sort(group->begin(), group->end(),
                             [](const api::SessionSummary* a,
                                const api::SessionSummary* b) {
                                 return a->updated_at > b->updated_at;
                             });

    auto tabs = div(ctx, mk(wrap.ent(), 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW), pixels(34.0f * std::ceil(378.0f / colW))})
            .with_margin(Margin{.top = pixels(8)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::Wrap)
            .with_transparent_bg()
            .with_debug_name("search_panel_tabs"));
    const std::vector<std::pair<std::string, int>> kinds = {
        {"All " + std::to_string(hits.size()), 0},
        {"Sessions " + std::to_string(sessions.size()), 1},
        {"Messages " + std::to_string(messages.size()), 2}};
    int tabAt = 1;
    for (const auto& [label, kind] : kinds) {
        auto b = button(
            ctx, mk(tabs.ent(), tabAt++),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(120), pixels(26)})
                .with_margin(Margin{.right = pixels(6)})
                .with_custom_background(st.kind == kind
                                            ? theme::hover_over(theme::panel_bg())
                                            : theme::Color{0, 0, 0, 0})
                .with_custom_text_color(st.kind == kind ? theme::text_primary()
                                                        : theme::text_secondary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_debug_name("search_panel_tab_" + std::to_string(kind)));
        if (b) st.kind = kind;
    }

    auto scroll = div(ctx, mk(wrap.ent(), 11),
        preset::ScrollPanel()
            .with_size(ComponentSize{pixels(colW),
                                     pixels(std::max(60.0f, paneH - 170.0f))})
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_debug_name("search_panel_results"));
    hanabi::apply_scroll_prefs(scroll.ent());
    int rowId = 1;
    const std::string coverage =
        !app.searchIndexingLine.empty()
            ? app.searchIndexingLine
            : app.searchIndex.coverage_line(app.catalog_size());
    if (!coverage.empty())
        div(ctx, mk(scroll.ent(), rowId++),
            ComponentConfig{}
                .with_label(coverage)
                .with_size(ComponentSize{pixels(colW), pixels(20)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("search_panel_coverage"));

    const auto group = [&](const char* name,
                           const std::vector<const api::SessionSummary*>& rows,
                           bool& showAll) {
        if (rows.empty()) return;
        div(ctx, mk(scroll.ent(), rowId++),
            ComponentConfig{}
                .with_label(std::string(name) + " (" + std::to_string(rows.size()) + ")")
                .with_size(ComponentSize{pixels(colW), pixels(26)})
                .with_margin(Margin{.top = pixels(8)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Left)
                .with_debug_name(std::string("search_panel_group_") + name));
        const std::size_t cap =
            (st.kind == 0 && !showAll) ? std::min<std::size_t>(rows.size(), 5)
                                       : rows.size();
        for (std::size_t i = 0; i < cap; ++i) {
            const api::SessionSummary* row = rows[i];
            const auto snippet = app.searchIndex.index.snippet(row->id, parsed);
            auto card = div(ctx, mk(scroll.ent(), rowId++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(colW), pixels(snippet ? 52.0f : 34.0f)})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_padding(Padding{.top = pixels(4), .left = pixels(8),
                                          .bottom = pixels(4), .right = pixels(8)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_corner_radius(6.0f)
                    .with_debug_name("search_panel_row_" + row->id));
            card.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            div(ctx, mk(card.ent(), 1),
                ComponentConfig{}
                    .with_label(row->title)
                    .with_size(ComponentSize{pixels(colW - 16.0f), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("search_panel_title"));
            if (snippet) {
                std::string shown;
                const auto chip = hanabi::search::line_chip(snippet->kind);
                if (!chip.empty()) shown += std::string(chip) + "  \xc2\xb7  ";
                shown += snippet->text;
                if (const auto more = snippet->more_line(); !more.empty())
                    shown += "  \xc2\xb7  " + more;
                div(ctx, mk(card.ent(), 2),
                    ComponentConfig{}
                        .with_label(shown)
                        .with_size(ComponentSize{pixels(colW - 16.0f), pixels(18)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_faint())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name("search_panel_snippet"));
            }
            if (card.ent().get<afterhours::ui::HasClickListener>().down)
                open_search_hit(app, row->id, parsed);
            if (snippet && snippet->more > 0) {
                const bool open = st.expanded.count(row->id) > 0;
                auto b = button(
                    ctx, mk(scroll.ent(), rowId++),
                    ComponentConfig{}
                        .with_label(open ? "Show less" : "Other matches")
                        .with_size(ComponentSize{pixels(130), pixels(22)})
                        .with_margin(Margin{.left = pixels(24)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::CAPTION)
                        .with_alignment(TextAlignment::Left)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_debug_name("search_panel_expand_" + row->id));
                if (b) {
                    if (open) st.expanded.erase(row->id);
                    else st.expanded.insert(row->id);
                }
                if (open)
                    for (const auto& line :
                         app.searchIndex.index.matching_lines(row->id, parsed)) {
                        std::string shown;
                        if (const auto chip = hanabi::search::line_chip(line.kind);
                            !chip.empty())
                            shown += std::string(chip) + "  \xc2\xb7  ";
                        shown += line.text;
                        div(ctx, mk(scroll.ent(), rowId++),
                            ComponentConfig{}
                                .with_label(shown)
                                .with_size(ComponentSize{pixels(colW - 32.0f), pixels(18)})
                                .with_margin(Margin{.left = pixels(24)})
                                .with_transparent_bg()
                                .with_custom_text_color(theme::text_faint())
                                .with_font_size(theme::type::SM)
                                .with_alignment(TextAlignment::Left)
                                .with_text_overflow(TextOverflow::Ellipsis)
                                .with_debug_name("search_panel_other_match"));
                    }
            }
        }
        if (cap < rows.size()) {
            auto b = button(
                ctx, mk(scroll.ent(), rowId++),
                ComponentConfig{}
                    .with_label("Show all " + std::to_string(rows.size()))
                    .with_size(ComponentSize{pixels(140), pixels(24)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_debug_name(std::string("search_panel_show_all_") + name));
            if (b) showAll = true;
        }
    };
    if (st.kind != 2) group("Sessions", sessions, st.showAllSessions);
    if (st.kind != 1) group("Messages", messages, st.showAllMessages);
    if (hits.empty()) {
        const bool partial = app.searchIndex.reading() &&
                             Settings::get().get_search_content();
        board_ui::empty_state(
            ctx, scroll.ent(), rowId++, colW, 220.0f, "search",
            partial ? "Nothing in what's been read so far"
                    : "No results for \xe2\x80\x9c" + st.draft + "\xe2\x80\x9d",
            partial ? "The message index is still reading. Give it a moment, "
                      "and the results will fill in as it goes."
                    : "Try fewer filters, a shorter phrase, or a word from the "
                      "conversation itself rather than its title.",
            "search_panel_no_results");
    }
}

}  // namespace ecs
