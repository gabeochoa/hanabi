#pragma once

// Renders the single collapsible sidebar.
//
//   Unfolded (full): a bare strip of window-drag space where the OS traffic
//     lights sit → a "VIEWS" section header with a panel toggle at its right →
//     six view rows on a 32px pitch → a rule → search + filter → one FLAT
//     activity-ordered session list → a footer (version left, actions right).
//   Folded (thin rail): icon-only smart views + a collapse/expand toggle in
//     the header. A blocked-count badge sits on the rail.
//
// The unfolded geometry is measured off the reference app (docs/visual-parity/REFERENCE_SPEC.md) and the
// numbers live in the kSb* constants below; change them there, not inline.
//
// Clicking a smart view swaps the main pane (SmartView). Clicking a thread row
// requests that thread be opened in a tab (handled by TabBarSystem/Loader).
// The collapse toggle flips layout.sidebarCollapsed; Cmd+B does the same.

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <future>
#include <thread>
#include <tuple>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../core/sidebar_query.h"
#include "../test_hooks.h"
#include "../settings.h"
#include "../ui/session_theme.h"
#include "../util/clipboard.h"
#include "../ui/link_detect.h"
#include "../util/prof.h"
#include "../version.h"
#include "../util/ellipsize.h"
#include "../util/format.h"
#include "../ui/snooze_menu.h"
#include "../native_snooze_prompt.h"
#include "../util/capture_clock.h"
#include "../util/prof.h"
#include "../util/text_cache.h"
#include "../util/text_epoch.h"
#include "../ui/accessibility.h"
#include "../ui/context_menu.h"
#include "../ui/control_state.h"
#include "pointer_state_system.h"
#include "../ui/icons.h"
#include "../ui/secondary_surface.h"
#include "../ui/snippet_highlight.h"
#include "../ui/status_mark.h"
#include "../ui/title_emoji.h"
#include <afterhours/src/plugins/ui/text_input/text_input.h>
#include "sidebar_buckets.h"
#include "search_hooks.h"
#include "view_editor.h"
#include "../search/suggestions.h"
#include "../ui/settings_catalog.h"
#include "../core/surface_tabs.h"
#include "folder_state.h"
#include "line_draw_state.h"
#include "subagent_parent_index.h"
#include "sidebar_rail.h"
#include "keyboard_focus.h"
#include "../api/disk_cache.h"
#include "thread_model.h"
#include "tab_model.h"
#include "sidebar_footer_status.h"
#include "child_rows.h"
#include "sidebar_hysteresis.h"
#include "settings_pane_list.h"
#include "layout_system.h"  // expanded_sidebar_width
#include "numeric_text.h"
#include "scroll_keep.h"
#include "../build_stamp.h"  // display_version
#include "../ui/transcript_copy.h"
#include "../ui/share.h"
#include "../ui/read_cursor.h"
#include "../keys.h"
#include "../util/latency.h"
#include "text_edit_actions.h"
#include "shell_chrome.h"
#include "bug_report_open.h"
#include "snooze_wake.h"
#include "catalog_board_data.h"
#include "thread_lifecycle.h"
#include "../ui/field_caret.h"
#include "../ui/field_chrome.h"
#include "ui_imports.h"

namespace ecs {

// The declarations and the small helpers. Large render methods are defined
// in sidebar_unit.cpp, sidebar_chrome_unit.cpp and sidebar_rows_unit.cpp,
// because this class defined whole in its header was the second-slowest
// translation unit in the build. Helpers under about forty lines stayed
// here, where the optimizer can still see through them.
struct SidebarSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>& ctx, float dt) override;

  private:
    // The app already indexes summaries by id for every other surface.
    // A second sorted index here rebuilt -- and re-sorted -- the whole
    // catalog on each change to answer the same question, and only a
    // live query in this sidebar ever asked it.
    const api::SessionSummary* indexed_summary(const AppComponent& app,
                                               const std::string& id) const {
        return app.find_summary(id);
    }

   int render_subagent_sidebar(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app, const std::string& q,
                               float panelW) {
       if (app.subagentListState == LoadState::Loading) {
           div(ctx, mk(parent, 8700),
               ComponentConfig{}
                   .with_label("Loading sub-agents\xe2\x80\xa6")
                   .with_size(ComponentSize{
                       pixels(panelW - kSbInset - kCountRightPad), pixels(34)})
                   .with_margin(Margin{.left = pixels(kSbInset)})
                   .with_transparent_bg()
                   .with_custom_text_color(theme::text_secondary())
                   .with_font_size(theme::type::MD)
                   .with_alignment(TextAlignment::Left)
                   .with_debug_name("subagents_loading"));
           return 0;
       }
       if (app.subagentListState == LoadState::Error) {
           div(ctx, mk(parent, 8701),
               ComponentConfig{}
                   .with_label(app.subagentListError)
                   .with_size(ComponentSize{
                       pixels(panelW - kSbInset - kCountRightPad), pixels(44)})
                   .with_margin(Margin{.left = pixels(kSbInset)})
                   .with_transparent_bg()
                   .with_custom_text_color(theme::destructive())
                   .with_font_size(theme::type::SM)
                   .with_alignment(TextAlignment::Left)
                   .with_debug_name("subagents_error"));
           return 0;
       }

       subagentMembers_.clear();
       int active = 0;
       int completed = 0;
       int blocked = 0;
       int failed = 0;
       // The one screen that lists every child, so the one that
       // hydrates the archived half -- once a catalog revision, merged
       // back into catalog order, and let go when the mode closes.
       if (subagentAllRevision_ != app.subagentCatalogRevision) {
           subagentAllRevision_ = app.subagentCatalogRevision;
           subagentCold_.clear();
           subagentAll_.clear();
           subagentAll_.reserve(app.child_catalog_size());
           for (const auto& child : app.subagentSessions)
               subagentAll_.push_back(&child);
           app.coldChildren.scan_rows([&](const api::SessionSummary& row) {
               subagentCold_.push_back(row);
               subagentAll_.push_back(&subagentCold_.back());
           });
           std::sort(subagentAll_.begin(), subagentAll_.end(),
                     [](const auto* a, const auto* b) {
                         return a->catalog_order < b->catalog_order;
                     });
       }
       {
       hanabi::prof::Scope collectScope("sidebar.subagent_collect");
       for (const auto* childPtr : subagentAll_) {
           const auto& child = *childPtr;
           const auto* parentSummary =
               q.empty() ? nullptr : indexed_summary(app, child.parent_id);
           const std::string parentTitle =
               parentSummary == nullptr ? std::string{} : parentSummary->title;
           if (!q.empty() && !model::title_matches(child.title, q) &&
               !model::title_matches(parentTitle, q))
               continue;
           subagentMembers_.push_back(&child);
           if (child.state == api::ThreadState::Running)
               ++active;
           else if (child.tag == api::ThreadTag::Failed)
               ++failed;
           else if (child.tag == api::ThreadTag::Blocked ||
                    child.tag == api::ThreadTag::Waiting)
               ++blocked;
           else
               ++completed;
       }
       }
       // The sub-agent list holds still too (iss-xxxx, the web's 9/20 fix:
       // "sidebar and sub-agent rows active within a minute keep their
       // places"). The catalog arrives newest-activity first, so with many
       // children working the rows fought for the top slot faster than one
       // could be clicked; the main list's hysteresis now holds this one.
       // Re-ordered only when the catalog or the query moved, or a 15 s
       // bucket turned (a hold expires), never per frame: the order is kept
       // and replayed, so an idle frame allocates nothing.
       {
           const std::int64_t now = capture_clock::inbox_now();
           const SubagentOrderKey key{app.subagentCatalogRevision, q, now / 15};
           if (!(key == subagentOrderKey_) || subagentOrdered_.size() != subagentMembers_.size()) {
               subagentOrderKey_ = key;
               hanabi::sidebar_hysteresis::apply(
                   subagentMembers_, hysteresis_[q.empty() ? "__subagents" : "__subagents_q"], now,
                   [](const api::SessionSummary* s) { return s->id; },
                   [](const api::SessionSummary* s) { return s->updated_at; });
               subagentOrdered_ = subagentMembers_;
           } else {
               subagentMembers_ = subagentOrdered_;
           }
       }

       auto head =
           div(ctx, mk(parent, 8710),
               ComponentConfig{}
                   .with_size(ComponentSize{percent(1.0f), pixels(48)})
                   .with_flex_direction(FlexDirection::Column)
                   .with_flex_wrap(FlexWrap::NoWrap)
                   .with_padding(Padding{.top = pixels(5),
                                         .right = pixels(kCountRightPad),
                                         .bottom = pixels(3),
                                         .left = pixels(kSbInset)})
                   .with_transparent_bg()
                   .with_debug_name("subagents_summary"));
       div(ctx, mk(head.ent(), 1),
           ComponentConfig{}
               .with_label("SUB-AGENTS")
               .with_size(ComponentSize{percent(1.0f), pixels(18)})
               .with_transparent_bg()
               .with_custom_text_color(theme::text_faint())
               .with_font_size(theme::type::MICRO)
               .with_letter_spacing(0.8f)
               .with_alignment(TextAlignment::Left));
       {
           const std::string reading =
               "active " + std::to_string(active) + "  \xc2\xb7  completed " +
               std::to_string(completed) + "  \xc2\xb7  failed " +
               std::to_string(failed) + "  \xc2\xb7  blocked " +
               std::to_string(blocked);
           const float countsW =
               std::max(40.0f, panelW - kSbInset - kCountRightPad);
           auto counts = div(ctx, mk(head.ent(), 2),
                             count_row(countsW, 18.0f)
                                 .with_debug_name("subagents_counts"));
           hanabi::a11y::set_name(counts.ent(), reading, hanabi::a11y::Role::None);
           numeric_text::render(ctx, counts.ent(), reading, 18.0f,
                                theme::text_secondary(),
                                theme::type::CHROME_BODY_PT, false,
                                afterhours::colors::FontWeight::Regular,
                                std::max(1.0f, countsW - kAhTextInset));
       }

       const int total = static_cast<int>(subagentMembers_.size());
       hanabi::prof::gauge("sidebar.subagent_matches", total);
       if (total == 0) {
           div(ctx, mk(parent, 8720),
               ComponentConfig{}
                   .with_label(q.empty() ? "No sub-agents"
                                         : "No matching sub-agents")
                   .with_size(ComponentSize{
                       pixels(panelW - kSbInset - kCountRightPad), pixels(32)})
                   .with_margin(Margin{.left = pixels(kSbInset)})
                   .with_transparent_bg()
                   .with_custom_text_color(theme::text_faint())
                   .with_font_size(theme::type::MD)
                   .with_alignment(TextAlignment::Left)
                   .with_debug_name("subagents_empty"));
           rowsRendered_ = rowsMatched_ = rowsFirst_ = 0;
           return 0;
       }

       const RowWindow window = row_window(parent, total, true);
       render_row_spacer(ctx, parent, 8721, window.above);
       for (int i = window.first; i < window.last; ++i) {
           const api::SessionSummary& child = *subagentMembers_[i];
           const auto* parentSummary = indexed_summary(app, child.parent_id);
           const std::string parentTitle =
               parentSummary == nullptr
                   ? std::string("unknown parent")
                   : fmtutil::ellipsize(parentSummary->title, 26);
           auto row = button(
               ctx, mk(parent, 8730 + i),
               ComponentConfig{}
                   .with_size(ComponentSize{percent(1.0f), pixels(kRowHeight)})
                   .with_flex_direction(FlexDirection::Row)
                   .with_flex_wrap(FlexWrap::NoWrap)
                   .with_align_items(AlignItems::Center)
                   .with_padding(Padding{.right = pixels(kCountRightPad),
                                         .left = pixels(kSbInset)})
                   .with_transparent_bg()
                   .with_custom_hover_bg(
                       theme::row_hover_wash())
                   .with_click_activation(ClickActivationMode::Press)
                   .with_roundness(0.0f)
                   .with_debug_name("subagent_row_" + child.id));
           // The slot stays when status marks are off, as it does on a
           // thread row: the titles in this list line up on it.
           div(ctx, mk(row.ent(), 1),
               ComponentConfig{}

                   .with_size(ComponentSize{pixels(16), pixels(24)})
                   .with_transparent_bg()
                   .with_on_draw_fg(
                       [glyph = sidebar_glyph(child),
                        show = row_mark_choices().status,
                        failed = child.tag == api::ThreadTag::Failed,
                        moment = row_moment(child, sidebar_glyph(child),
                                            child.tag == api::ThreadTag::Failed)](RectangleType rect) {
                           if (show)
                               draw_mark(rect, glyph, theme::chrome::sidebar(), failed, moment);
                       }));
           auto text =
               div(ctx, mk(row.ent(), 2),
                   ComponentConfig{}
                       .with_size(ComponentSize{
                           pixels(std::max(40.0f, panelW - kSbInset -
                                                      kCountRightPad - 16.0f)),
                           pixels(kRowHeight)})
                       .with_flex_direction(FlexDirection::Column)
                       .with_flex_wrap(FlexWrap::NoWrap)
                       .with_transparent_bg());
           div(ctx, mk(text.ent(), 1),
               ComponentConfig{}
                   .with_label(fmtutil::ellipsize(child.title, 30))
                   .with_size(ComponentSize{percent(1.0f), pixels(17)})
                   .with_transparent_bg()
                   .with_custom_text_color(theme::text_primary())
                   .with_font_size(theme::type::SM)
                   .with_alignment(TextAlignment::Left));
           div(ctx, mk(text.ent(), 2),
               ComponentConfig{}
                   .with_label(parentTitle)
                   .with_size(ComponentSize{percent(1.0f), pixels(13)})
                   .with_transparent_bg()
                   .with_custom_text_color(theme::text_faint())
                   .with_font_size(theme::type::MICRO)
                   .with_alignment(TextAlignment::Left));
           if (row) {
               app.requestOpenTab = child.id;
               app.requestOpenTabPane = app.focusedPane;
               app.requestOpenTabKeep = false;
               app.view = SmartView::Chat;
           }
       }
       render_row_spacer(ctx, parent, 8722, window.below);
       rowsRendered_ = window.last - window.first;
       rowsMatched_ = total;
       rowsFirst_ = window.first;
       return rowsRendered_;
   }

    // ---- drop-zone line (drag-to-reorder) ----
    // One absolutely-positioned hairline for the WHOLE list, drawn only while a
    // drag is live — not a per-row affordance. Its y was computed from the
    // dragged group's rendered band (render_group), so the line the user sees
    // and the slot the drop uses are the same number. Clamped to the scroll
    // viewport so a drag past the last row cannot paint over the chrome.
    // A small plate following the pointer, naming what letting go
    // would do. The gesture's own words, where the reader is looking,
    // rather than a tooltip that waits for them to stop.
    void render_drag_pill(UIContext<InputAction>& ctx, Entity& uiRoot,
                          const std::string& text, const char* dbg) {
        const float w = std::ceil(theme::text_px(text, theme::type::CHROME_BODY)) + 20.0f;
        const float x = std::clamp(ctx.mouse.pos.x + 14.0f, 4.0f,
                                   std::max(4.0f, hanabi::viewport::width() - w - 4.0f));
        const float y = std::clamp(ctx.mouse.pos.y + 14.0f, 4.0f,
                                   std::max(4.0f, hanabi::viewport::height() - 30.0f));
        div(ctx, mk(uiRoot, 8891),
            ComponentConfig{}
                .with_label(text)
                .with_size(ComponentSize{pixels(w), pixels(24)})
                .with_absolute_position()
                .with_translate(x, y)
                .with_custom_background(theme::accent_fill())
                .with_custom_text_color(theme::on_fill(theme::accent_fill()))
                .with_font_size(theme::type::CHROME_BODY)
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Center)
                .with_corner_radius(12.0f)
                .with_render_layer(21)
                .with_ignore_pointer_events()
                .with_debug_name(dbg));
    }

    void render_drop_line(UIContext<InputAction>& ctx, Entity& uiRoot,
                          AppComponent& app, const LayoutComponent::Rect& r,
                          float scrollH) {
        namespace lc = hanabi::lifecycle;
        if (app.lifecycle.range.active()) {
            // The release resolves here, after the rows drew: a row
            // click on the same frame still sees the range standing and
            // doesn't also open the thread under the pointer.
            if (ctx.mouse.just_released || !ctx.mouse.left_down) {
                if (!app.lifecycle.range.cancelled)
                    app.lifecycle.ask(app.lifecycle.range.verb,
                                      app.lifecycle.range.ids);
                app.lifecycle.range = lc::Range{};
                return;
            }
            if (!app.lifecycle.range.cancelled &&
                !app.lifecycle.range.ids.empty())
                render_drag_pill(
                    ctx, uiRoot,
                    lc::act_label(app.lifecycle.range.verb,
                                  static_cast<int>(app.lifecycle.range.ids.size())),
                    "range_drag_pill");
            return;
        }
        if (!app.rowDrag.live) return;
        if (app.lifecycle.drop) {
            // Another section: light where the row would land and say
            // what landing there means, instead of a reorder line that
            // promises a slot in a list the row is leaving.
            for (const lc::Band& band : app.lifecycle.bands_shown)
                if (band.key == app.lifecycle.drop_section)
                    div(ctx, mk(uiRoot, 8890),
                        ComponentConfig{}
                            .with_size(ComponentSize{
                                pixels(r.width - 8.0f),
                                pixels(std::max(0.0f, band.bottom - band.top))})
                            .with_absolute_position()
                            .with_translate(r.x + 4.0f, band.top)
                            .with_custom_background(theme::wash(theme::accent(), 0.14))
                            .with_border(theme::accent(), pixels(1.0f))
                            .with_corner_radius(8.0f)
                            .with_render_layer(20)
                            .with_ignore_pointer_events()
                            .with_debug_name("section_drop_zone"));
            render_drag_pill(ctx, uiRoot,
                             lc::verb_word(*app.lifecycle.drop),
                             "section_drag_pill");
            return;
        }
        const float top = dragClipH_ > 0.0f
                              ? dragClipTop_
                              : r.y + scroll_top_offset(
                                          app.collapsedFolders.count(kViewsKey) == 0);
        const float height = dragClipH_ > 0.0f ? dragClipH_ : scrollH;
        float y = std::clamp(app.rowDrag.lineY, top, top + height - 2.0f);
        div(ctx, mk(uiRoot, 8890),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(r.width - kRowLeftInset - 8.0f),
                                         pixels(2)})
                .with_absolute_position()
                .with_translate(r.x + kRowLeftInset, y)
                .with_custom_background(theme::accent())
                .with_roundness(0.0f)
                .with_render_layer(20)
                .with_debug_name("row_drop_line"));
    }

    // ---- right-click menu on a thread row ----
    // Anchored at the cursor, above everything. Rename… is offered only when
    // the backend actually has the verb; Archive and Mute are machine-local,
    // so they are
    // always there.
    // ---- the folded rail below the shelf (iss-xxxx) -------------------------
    // The reference's collapsed sidebar (D123456789..D123456789): under the
    // shelf icons, a search glyph styled as one more shelf row, a hairline,
    // and one dot per thread Home lists (sidebar_rail.h has the arithmetic).

    // The search glyph: the rail has no room for a field, so it opens the
    // sidebar and puts the caret in the search field there.
    void render_rail_search(UIContext<InputAction>& ctx, Entity& parent,
                            LayoutComponent& layout);

    // The hairline between the search glyph and the dots: the expanded
    // column's rule colour, across the whole rail.
    void render_rail_rule(UIContext<InputAction>& ctx, Entity& parent) {
        div(ctx, mk(parent, 62),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(1.0f)})
                .with_margin(Margin{.top = pixels(4.0f)})
                .with_custom_background(theme::border())
                .with_roundness(0.0f)
                .with_debug_name("rail_rule"));
    }

    // One dot per Home thread, scrolling by whole rows under two arrow slots.
    void render_rail_dots(UIContext<InputAction>& ctx, Entity& parent,
                          Entity& uiRoot, AppComponent& app,
                          const LayoutComponent::Rect& r);

    // The card a dot opens: the thread's name and the last message you sent
    // it, beside the rail with its arrow on the dot.
    void render_rail_card(UIContext<InputAction>& ctx, Entity& uiRoot,
                          AppComponent& app, const LayoutComponent::Rect& r);

    // The card's second line. The reference reads the session's events
    // newest-first from the server (D123456789/6); Hanabi has no such read
    // that leaves a dormant session asleep (get_session attaches a
    // subscription), so this quotes what the client already holds: the
    // transcript open in a pane, else the one cached on disk -- read on a
    // worker, once per thread and catalog stamp.
    std::string rail_peek_line(AppComponent& app, const api::SessionSummary& s);
    // The loader's rule (LoaderSystem::disk_cache_enabled): the mock backend
    // keeps no disk cache unless a fixture asks for one.
    static bool rail_disk_cache_on(const AppComponent& app) {
        static const bool mockDisk = [] {
            const char* v = std::getenv("HANABI_MOCK_DISK_CACHE");
            return v != nullptr && *v == '1';
        }();
        return app.backend_label != "mock" || mockDisk;
    }

    void render_row_menu(UIContext<InputAction>& ctx, Entity& uiRoot,
                         AppComponent& app);

    static hanabi::surface::MenuKeys menu_keys_for(AppComponent& app) {
        return take_menu_keys(app);
    }

    static constexpr const char* kFolderMenuPrefix = "\x1f" "folder:";

    // A web-app folder header's menu: Rename... and Delete Folder (the
    // threads are not deleted; the server nulls their placement and they fall
    // back to Recents).
    // The list options menu (the filter button by the sidebar search; the
    // reference's List options, 0.8.9 D123456789 / reference_gaps.md D54): the
    // automated-threads filter, then a Last active section -- Any time /
    // Today / Yesterday / Choose date… -- that writes the same `last_active:`
    // token the search field reads, so typing it and picking it are one
    // filter. The row in force carries a tick.
    static constexpr const char* kListMenuId = "\x1f" "list";
    static constexpr const char* kBulkMoveMenuId = "\x1f" "bulk-move";
    static constexpr const char* kBulkTriageMenuId = "\x1f" "bulk-triage";
    static constexpr const char* kSpaceMenuPrefix = "\x1f" "space:";
    static constexpr const char* kSavedMenuId = "\x1f" "saved";
    static constexpr const char* kManageMenuId = "\x1f" "manage";

    // One menu, native where the platform offers it and drawn where it
    // doesn't, returning the picked action id. Dismissal closes it here so
    // callers only act on a pick.
    std::optional<std::string> run_simple_menu(
        UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app,
        const std::string& scope, const char* dbg, const char* title,
        const std::vector<hanabi::surface::MenuItem>& items, int base = 8895);

    // A board row appears only while the board holds real data. The Spaces
    // list is that data here; every other panel carves the catalog itself,
    // empty catalog included, because an empty list is its answer.
    static bool panel_draws(const AppComponent& app, const std::string& id) {
        return id != "spaces" || spaces_hold_data(app);
    }

    void select_panel(AppComponent& app, const std::string& id);

    // The Saved views dropdown: every view the reader made, then the doors
    // to save the current filter or clear the lit one. Custom views don't
    // draw as panel rows whatever they hold.
    void render_saved_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app);

    void open_save_view_prompt(AppComponent& app) {
        const auto& store = Settings::get().saved_views();
        const hanabi::views::SavedView* current = store.find(app.sidebarPanel);
        if (current == nullptr) current = &store.resolve(std::nullopt);
        app.renameSessionId = model::kSaveViewPrompt;
        app.renameDraft =
            hanabi::views::derived_name(*current, app.currentWorkspace, app.searchQuery);
        app.renameError.clear();
        app.renameOpen = true;
    }

    // Manage, from the hidden line: bring a panel back, or restore the
    // defaults. Custom hidden views don't raise this count and aren't here.
    void render_manage_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
        auto& store = Settings::get().saved_views_mut();
        std::vector<hanabi::surface::MenuItem> items;
        for (const auto* def : store.hidden_panels()) {
            hanabi::surface::MenuItem m{"Show " + def->name, "manage_show_" + def->id,
                                        false, false};
            m.action_id = "show:" + def->id;
            items.push_back(std::move(m));
        }
        if (store.has_deleted_built_ins()) {
            items.push_back(hanabi::surface::MenuItem::divider("manage_rule"));
            hanabi::surface::MenuItem m{"Restore Default Views", "manage_restore", false, false};
            m.action_id = "restore";
            items.push_back(std::move(m));
        }
        const auto picked = run_simple_menu(ctx, uiRoot, app, "manage", "manage_menu",
                                            "SIDEBAR PANELS", items, 8896);
        if (!picked || picked->empty()) return;
        if (picked->rfind("show:", 0) == 0) {
            if (store.show_panel(picked->substr(5))) Settings::get().save_views();
        } else if (*picked == "restore") {
            if (store.restore_defaults() > 0) Settings::get().save_views();
        }
    }
    // A Space header's menu: Space settings… (the reference's header menu).
    void render_space_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
        const std::string spaceId = app.rowMenuViewId.substr(std::string(kSpaceMenuPrefix).size());
        std::vector<hanabi::surface::MenuItem> items;
        hanabi::surface::MenuItem settings{"Space settings\xe2\x80\xa6", "space_menu_settings", false, false};
        settings.action_id = "settings";
        items.push_back(std::move(settings));
        hanabi::surface::MenuMetrics metrics;
        metrics.width = hanabi::surface::kContextMenuW;
        const std::string scope = "space:" + spaceId;
        hanabi::surface::MenuResult result;
        std::string pickedAction;
        if (!app.rowMenuNativeTried) {
            app.rowMenuNativeTried = true;
            app.rowMenuFocusBefore = static_cast<long long>(ctx.focus_id);
            hanabi::surface::native_menu_open(app.nativeRowMenu, scope, "space_menu", items, app.rowMenuX,
                                              app.rowMenuY, static_cast<long long>(ctx.focus_id));
        }
        if (app.nativeRowMenu.open()) {
            (void)menu_keys_for(app);
            result = hanabi::surface::native_menu_frame(ctx, uiRoot, 8894, "space_menu", app.nativeRowMenu, scope);
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = app.nativeRowMenu.action_of(result.activated);
        } else {
            result = hanabi::surface::context_menu(ctx, uiRoot, 8894, metrics, app.rowMenuX, app.rowMenuY,
                                                   "SPACE", "space_menu", items, app.menuCursor,
                                                   menu_keys_for(app), hanabi::surface::kContextMenuLayer,
                                                   std::string_view());
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = items[result.activated].action_id;
        }
        if (result.activated != hanabi::surface::kNoMenuRow || result.dismissed || result.cancelled) {
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            app.close_row_menu();
            if (pickedAction == "settings") app.open_space_settings(spaceId);
        }
    }
    // The one Filter button's menu. Grouping and sorting live here rather
    // than only in Settings, hidden panels recover from here too, and the
    // title-shape "scheduled threads" guess the reference doesn't have is
    // gone.
    void render_list_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app);

    void render_folder_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app);

    // The shelf row's menu: the reference's SmartViewRow menu, item for item
    // and rule for rule. Rename is offered on a view the reader made and
    // withheld on a built-in (a built-in is re-adopted from its definition at
    // launch, so a new name would revert). Delete IS offered on a built-in --
    // it sticks in the store's removed list -- and Restore Default Views is
    // the way back, offered only while some built-in is missing (an item that
    // can do nothing is an item a reader tries once and stops trusting). Save
    // Current Filter As... snapshots what the reader is looking at NOW through
    // the same prompt the shelf header uses. Every action acts on the view the
    // menu was opened on, never on whichever view is lit.
    void render_view_menu(UIContext<InputAction>& ctx, Entity& uiRoot,
                          AppComponent& app);

    // Delete a shelf, and move off it if it was the one being shown. Home
    // is where the list lands, and the selection is persisted with the
    // store so a restart lands on the same shelf.
    void delete_view(AppComponent& app, hanabi::views::Store& store,
                     const std::string& viewId) {
        const hanabi::views::SavedView* v = store.find(viewId);
        if (v == nullptr) return;
        const bool panelGone = v->builtIn && app.sidebarPanel == viewId;
        const bool viewLit = !v->builtIn && app.savedViewId == viewId;
        if (!store.remove(viewId)) return;
        Settings::get().save_views();
        if (viewLit || (panelGone && app.savedViewId.empty())) {
            select_panel(app, "home");
        } else if (panelGone) {
            // A saved view stands on this panel, and it's still what's on
            // screen, so the view stays lit. The panel under it can't stay
            // named, though: this is the stale pair that a later launch
            // would have to guess its way out of.
            app.sidebarPanel = "home";
            Settings::get().set_sidebar_panel("home");
        }
    }

    // The built-in shelf rows are drawn by name; this is the one map from a
    // built-in's store id to the SmartView its row lights.
    static std::optional<SmartView> smart_view_of(std::string_view builtInId) {
        if (builtInId == hanabi::views::kHomeId) return SmartView::Home;
        if (builtInId == hanabi::views::kBlockedId) return SmartView::Blocked;
        if (builtInId == hanabi::views::kReviewId) return SmartView::Review;
        if (builtInId == hanabi::views::kPinnedId) return SmartView::Starred;
        if (builtInId == hanabi::views::kArchivedId) return SmartView::Archived;
        return std::nullopt;
    }
    static std::string_view built_in_id_of(SmartView view) {
        switch (view) {
            case SmartView::Home: return hanabi::views::kHomeId;
            case SmartView::Blocked: return hanabi::views::kBlockedId;
            case SmartView::Review: return hanabi::views::kReviewId;
            case SmartView::Starred: return hanabi::views::kPinnedId;
            case SmartView::Archived: return hanabi::views::kArchivedId;
            default: return {};
        }
    }

    // ---- MEASURED the reference app sidebar geometry (REFERENCE_SPEC.md + ref/01_home.png)
    // Every number here was read off the reference, not chosen. The unfolded
    // column stacks in exactly this order, and the sum is the list's top edge:
    //   kSbTitlebarH 36 | kSbStripH 28 | views 4 + 6*32 | rule 4 | search 32 |
    //   kSbListGap 4  ->  list at y=300, first glyph centre y=316
    static constexpr float kSbTitlebarH = 32.0f;
    static constexpr float kSbStripH = 0.0f;
    static constexpr float kSbViewsTopPad = 8.0f;
    static constexpr float kSbViewRowH = 31.0f;  // 29 wash + 2 gap
    // The selected fill is shorter than the pitch and rounded; both measured
    // off the reference (fill y69..97 inside a row starting at 68, first row
    // x3..276 against a middle of x0..278).
    static constexpr float kSbViewFillInset = 2.0f;
    // Where the fill's own box starts inside the pitch, and how far its
    // content is padded from that box's top. They move in opposite directions
    // by design: the fill was a pixel above the reference's while the label,
    // the icon and the row's whole content were exactly on it, so the two have
    // to be adjusted together or a fix to one is a regression in the other.
    static constexpr float kSvFillTop = 0.0f;
    static constexpr float kSvPadTop = 7.0f;
    // The pitch stays 32 even though the reference's own is ~32.2: it is a
    // SwiftUI layout captured at 2x and halved, so its rows sit on fractional
    // rows that no integer pitch matches -- 32 puts Blocked and Review exactly
    // right and Archived 1px high, 32.2 the other way round. 32 wins because
    // this constant ALSO sets where the session list starts, and a fractional
    // pitch moved every row of the list a pixel down: sidebar 10.89% -> 13.01%,
    // list 14.25% -> 17.18%. Six view rows are not worth twenty list rows.
    static constexpr float kSbViewFillRadius = 6.0f;
    static constexpr float kSbHiddenH = 26.0f;
    static constexpr float kSbSavedH = 38.0f;  // 5 + 28 + 5
    static constexpr float kSbSectionH = 25.0f;
    // A fixed band's scroller, however many rows it holds: eight whole
    // rows and enough of the ninth to say there's more. The band is prime
    // space, so a long provider history scrolls inside its section
    // rather than pushing Saved views and the list off the window.
    static constexpr float kSbBandScrollH = 224.0f;
    // A scrolling chat band's bar, pinned rather than scaled with the
    // window, and the room its rows give up while it stands there. The
    // main list can afford an overlay bar because it only draws one
    // under the pointer; a 224-point band keeps its bar up so the band
    // says it scrolls, and at a tall window the library's scaled
    // thickness grew past the eight points a row leaves its age, which
    // put the thumb over the "h" in every age it crossed. Eight is the
    // bar the transcript already pins, and the rows narrow by the same
    // eight, so the age column keeps a whole bar of clearance instead
    // of depending on how tall the window happens to be.
    static constexpr float kSbBandScrollbarW = 8.0f;
    static constexpr float kSbBandScrollbarGutter = kSbBandScrollbarW;
    static constexpr float kSbRuleH = theme::chrome::SPACE_1;
    static constexpr float kSbSearchH = 37.0f;
    static constexpr float kSbFieldH = 27.0f;
    static constexpr float kSbListGap = 8.0f;
    static constexpr float kSbFooterH = theme::chrome::HIT;
    static constexpr float kSbInset = 8.0f;
    // ---- shared count-column geometry (gap #18: afterhours has no flex-grow)
    // The view rows and the session rows both show a right-aligned count. To
    // land every count at the SAME right-edge x, we reserve one count-column
    // width + one right inset consistently and size the preceding label column
    // in PIXELS (label = panelW − left − reserved), so the count box always
    // starts at the same x regardless of section. This is the best we can do
    // without flex-grow, and it makes the count families flush to one edge.
    static constexpr float kCountRightPad = 9.0f;  // inset from panel right
    // Folded (rail) icon column: one left inset + one slot width shared by the
    // header collapse toggle AND every smart-view icon, so glyphs (which
    // draw_fg centers in their slot) line up on ONE flush-left vertical line.
    // Inset ~ the unfolded content's left padding; slot = the toggle btn box.
    static constexpr float kRailIconInset = 3.0f;
    static constexpr float kRailIconSlot = 28.0f;
    // Defect #2: cap the rows shown in an expanded group at kBucketCap; beyond
    // that a "Show N more…" expander row is rendered instead of the full wall,
    // so no single time-bucket / folder dumps a 90-row scroll-pit on first
    // open. 12 fills a typical viewport-worth of rows while staying scannable.
    // The expander row is given a fixed id offset near the TOP of a group's
    // id slot so it never collides with a capped body row (base+1..base+12).
    static constexpr int kBucketCap = 1 << 30;  // ordinary sections are not capped
    static constexpr int kMoreRowIdOffset = 199;
    static constexpr int kSpacerAboveIdOffset = 197;
    static constexpr int kSpacerBelowIdOffset = 198;
    // One row, measured on the preview crop rather than argued from a
    // placeholder: the section band is 25, the rows under it pitch at 25,
    // and a panel wash is 29 with 7 above and below the same 15pt title
    // line (5 + 15 + 5 here, 7 + 15 + 7 there, 6 + 15 + 6 in the search
    // field). The reference's measuredHeight of 34 is an estimate for
    // layout, not the drawn height, and hardcoding it made every row nine
    // points too tall.
    static constexpr float kRowHeight = 25.0f;
    // The snippet line a row grows while the list is being searched.
    static constexpr float kSnippetH = 16.0f;
    // A session row's left inset and its leading status-glyph slot. The reference app puts
    // the glyph's centre at x=15.5 and the title's first ink at x=28, so the
    // slot is 13 wide from kSbInset.
    static constexpr float kRowLeftInset = kSbInset;
    static constexpr float kGlyphW = 16.0f;   // leading mark slot
    // kRowTitlePad DOES NOT PLACE THE TITLE, and it is no longer asked to.
    // afterhours draws a label's text from the ELEMENT's own rect plus its
    // private 5px text margin and ignores the element's padding entirely
    // (afterhours_gaps.md #85, #91) — measured here: built at 6, 7 and 20 the
    // captures are byte-identical except where the wider budget re-ellipsized
    // three rows. So this constant is a WIDTH budget for fit_to_width and
    // nothing else, the `.with_padding` that used to sit on the title element
    // is GONE rather than left in as decoration (it would have moved every
    // title six pixels right the day #85 is fixed upstream), and the title's
    // first ink lands at kRowLeftInset + kGlyphW + kAhTextInset + kRowTitleLead.
    //
    // Without the lead that is 27, and the reference's is 28. That one pixel,
    // uniform across all nineteen visible rows, was the whole of the list
    // region's remaining parity headroom: six rounds read the comment above,
    // believed the text was at 28, measured the ink as 77-86% of the
    // reference's and concluded rasterizer. kRowTitleLead is the pixel,
    // applied as a MARGIN — which moves an element and its text together, the
    // way render_snippet below already documents and the way gap #85's escape
    // list wrongly rules out.
    static constexpr float kRowTitlePad = 6.0f;
    static constexpr float kRowTitleLead = 1.0f;
    // Ellipsize by MEASURED width, not by a chars-times-average-advance
    // budget: the estimate is calibrated to one font at one size, so it either
    // clips a title early or overflows the column when either changes.
    // Only the rows in the viewport reach this, so the cost is bounded by
    // viewport height rather than by list size.
    // Ellipsize `text` to fit `maxW` at font size `px`, memoized.
    //
    // The ALGORITHM is hanabi::text::fit_to_width (src/util/ellipsize.h), which
    // is where the note on why it stopped being a linear scan lives. What is
    // here is the other half of the fix, and the bigger one: a row's title, its
    // font size and its column width are all the same this frame as last, and
    // an idle frame should re-measure nothing at all.
    //
    // The cache is keyed on the WHOLE argument tuple of a pure function, so it
    // cannot go stale on its own -- a changed title is a different key, not an
    // invalid entry, and there is nothing to invalidate on a theme change or a
    // catalog refresh. The one thing that DOES invalidate it is a font swap,
    // which changes no key at all (src/util/text_epoch.h); the shared cache
    // handles that, which is half the reason this is no longer a hand-rolled
    // map.
    //
    // The other half is the BOUND. This used to hold 4096 entries and CLEAR
    // itself on reaching them, which is the wrong shape twice over: a clear
    // throws away the resident rows along with the tail, and it does it at the
    // moment the working set is largest. The working set is not the 38 rows on
    // screen -- the sidebar's collapse is ANIMATED, so every frame of a fold
    // draws those rows at a different width and mints a new key each time.
    // Measured, six folds: 220 entries, ~30 per fold. That is 130 folds from a
    // wholesale clear, and it arrives with no warning and no symptom except a
    // cold frame.
    //
    // src/util/text_cache.h evicts the least recently used one instead, and
    // holds the rows drawn every frame however long the tail gets -- the
    // property tests/unit/test_text_cache.cpp calls "a resident working set
    // survives a scan". Its lookup is heterogeneous, which the hand-rolled
    // version was too and for a reason worth keeping written down: a first
    // version built an owning key to search with and returned the hit by
    // value, and `sample` still put this function at 15% of the main thread
    // afterwards, because replacing quadratic measurement with a pair of
    // mallocs is a smaller win than it sounds.
    //
    // The returned reference is valid until the next call that MISSES. Every
    // caller hands it straight to with_label, which copies, so nothing
    // outlives its entry.
    static const std::string& fit_to_width(std::string_view text, float px,
                                           float maxW) {
        static const std::string kEmpty;
        if (maxW <= 0.0f) return kEmpty;

        // 512: the 38 resident rows, plus room for several folds' worth of
        // intermediate animation widths before the oldest of them is dropped.
        constexpr std::size_t kFitEntries = 512;
        static hanabi::text::TextKeyCache<std::string> cache(kFitEntries);

        if (const std::string* hit = cache.find(text, px, maxW)) {
            hanabi::prof::tick("cache.fit_hit");
            return *hit;
        }
        hanabi::prof::tick("cache.fit_miss");

        const std::string owned{text};
        // Emoji in a title draw as one-em pictures, so they're priced
        // as those boxes here rather than as the replacement marks
        // the text ruler knows about. Titles without any keep the
        // ordinary ellipsizer exactly.
        std::string fitted = hanabi::emoji::fit(
            owned, maxW, px,
            [px](const char* s) { return theme::text_px(s, px); });
        const std::string& out =
            cache.put(text, px, maxW, std::move(fitted));
        hanabi::prof::gauge("cache.fit_entries", cache.size());
        return out;
    }

    // The collapsedFolders sentinel that folds the VIEWS section. Reusing that
    // set keeps this out of AppComponent, which several systems share.
    static constexpr const char* kViewsKey = "__views__";
    // Sentinel for the search row's filter toggle: hide automated/cron rows.
    static constexpr const char* kHideAutoKey = "__hide_automated__";
    // Where the scrollable list starts, measured down from the sidebar's top.
    // This is the SUM of the fixed column above it, so the drop-zone line, the
    // scroll extent and the rendered rows can never disagree about where the
    // list is — the previous hand-maintained constant drifted from the widgets.
    // Where the scrollable list starts this frame. The column above it is
    // no longer a fixed six rows -- panels can be hidden, Multiplexes come
    // and go, a failure card stands or doesn't -- so for_each_with measures
    // the real stack each frame and this reads that one answer.
    float columnTop_ = 0.0f;
    float scroll_top_offset(bool = true) const { return columnTop_; }
    // ---- text helpers ----


    // Compact right-aligned per-row timestamp derived from `updated_at`
    // (relative to `now`). Recent rows read as a relative age ("now","5m",
    // "3h","2d","4w"); anything older than the finest week bucket reads as an
    // absolute short date ("Jul 28") so a year-old row isn't a giant "58w".
    // Returns "" for an unknown (0) or future timestamp so the slot stays
    // blank rather than lying. Pure + now-injected for headless testing.
    static std::string row_time_label(int64_t updated_at, int64_t now) {
        if (updated_at <= 0 || updated_at > now) return "";
        return ecs::model::sidebar_age(updated_at, now);
    }

    // ---- display-only title normalization (defect #10: "[P]" prefix leak) --
    // Real + mock rows use the app's title convention where a leading "[P] "
    // (parked / needs-you) drives the row's RED attention triangle via the
    // state model (http_client.cpp derive_state keys the parked state off this
    // exact prefix; the mock hands the same shape). Once that glyph is drawn,
    // the literal "[P] " in the title text is redundant noise sitting right
    // next to the shape that already means the same thing. So for DISPLAY only
    // we strip a single leading "[P] " (or bare "[P]"). This never mutates the
    // underlying SessionSummary — the state/tag/glyph derivation still sees the
    // original title, so the attention triangle is unchanged; we only clean the
    // string handed to the row's title label. Conservative: strips exactly one
    // leading occurrence, case-sensitive, so it can't chew into real titles.
    static std::string strip_parked_prefix(const std::string& title) {
        return fmtutil::display_title(title);  // shared canonical impl
    }
    // The same answer without the copy, for the per-row render path. The view
    // aliases `title`, which lives in app.sessions and outlives the call.
    static std::string_view display_title_view(const std::string& title) {
        return fmtutil::display_title_view(title);
    }

    // ---- automated / scheduled row detection -------------------------------
    // A real backend mixes human conversations with scheduled/cron sessions
    // ("Schedule: nightly backfill", "scheduler-tick", "continuous-triage-tick").
    // This answers ONE question, for ONE caller: the search row's explicit
    // "hide automated rows" toggle, which the reader turns on when they want
    // them gone.
    //
    // It used to also de-emphasize every such row unasked — a fainter title
    // and a separate "automated" glyph in the status slot — and that was a
    // guess with no design behind it. The reference app draws `scheduler-tick` exactly like
    // every other row (ref/01_home.png, row 3: the same blue arc as the two
    // live runs around it), because a scheduled thread that is RUNNING is a
    // thread that is running; how it was started is not its status. Worse, the
    // rule decided a row's whole appearance from the SHAPE OF ITS TITLE, so
    // renaming a thread changed what the list said about it, and a blocked
    // cron tick — the one that most wants you — read as the quietest row on
    // screen. An opt-in filter is the honest form of the same idea: the reader
    // says "not now", rather than the client deciding some threads matter less.
    //
    // The heuristic itself is `ecs::model::is_automated_title` (sidebar_buckets
    // .h), which is where the collection that applies it now lives.
    //
    // ASCII-lowercase a copy (search is case-insensitive; titles are UTF-8 but
    // case-folding only the ASCII range is sufficient for these labels).
    static std::string lower(const std::string& s) {
        return fmtutil::to_lower(s);
    }

    // Draw a small folder chevron: pointing DOWN when expanded, RIGHT when
    // collapsed (mirrors the mock, whose .chev rotates -90deg on .collapsed).
    // Drawn as a filled triangle so it stays crisp without needing a separate
    // rotated atlas cell (the atlas has no chevron-right).
    static void draw_chevron(RectangleType rect, bool collapsed,
                             theme::Color c) {
        hanabi::glyph::chevron(rect, collapsed, c);
    }

    // ---- attention model helpers ----
    // Delegate the pure classification to the graphics-free, headlessly-tested
    // ecs::model layer so the tested logic IS the shipped logic.
    static bool is_attention(api::ThreadState s) {
        return ecs::model::is_attention(s);
    }
    // The smart-view counts the shelf actually badges, in ONE pass.
    //
    // This was two passes computing four numbers, of which two were thrown
    // away. blocked_count() walked app.sessions for the blocked total; the
    // caller then walked it again for review, starred and archived. Starred
    // and archived went nowhere -- Pinned and Archived carry NO badge in
    // either client (`SmartView.showsAttentionBadge` is false for them) and
    // both rows pass -1. A comment said "other things read them"; nothing
    // does, and nothing has for as long as the rows have passed -1.
    //
    // So: one traversal instead of two, and two predicates per session
    // instead of four. The second pass was not merely redundant work, it paid
    // the cache misses over again -- by the time it started, the first had
    // long since evicted the front of a 2000-element catalog.
    //
    // The answer now caches on catalog revision, snoozes and visibility
    // rules. That was not safe to assume when this was one pass, but every
    // catalog writer -- replacement, star, archive, mute, modes and attach
    // facts -- bumps the revision, and the buckets already trust it for
    // the list itself. A badge therefore cannot outlive the rows it counted.
    using ViewCounts = model::PanelCounts;
    ViewCounts view_counts(const AppComponent& app,
                           const std::set<std::string>& snoozed) const {
        hanabi::prof::Scope _p("sidebar.view_counts");
        const auto rules = visibility_rules(app);
        const auto& settlement = settlement_inputs();
        if (viewCountsValid_ &&
            viewCountsRevision_ == app.sessionCatalogRevision &&
            viewCountsSnoozed_ == snoozed &&
            viewCountsSettlement_ == settlement &&
            viewCountsRules_.showHidden == rules.showHidden &&
            viewCountsRules_.hidePattern == rules.hidePattern &&
            viewCountsRules_.showAutomation == rules.showAutomation)
            return viewCounts_;
        ViewCounts c;
        for (const auto& s : app.sessions) {
            if (model::is_archived(s) || snoozed.count(s.id) > 0) continue;
            if (!model::sidebar_visible(s, rules)) continue;
            if (model::settlement_of(s, false, settlement).settled) continue;
            if (model::in_blocked_view(s)) ++c.blocked;
            else if (model::in_review_view(s)) ++c.review;
        }
        c.home = c.blocked + c.review;
        viewCountsRevision_ = app.sessionCatalogRevision;
        viewCountsSnoozed_ = snoozed;
        viewCountsSettlement_ = settlement;
        viewCountsRules_ = rules;
        viewCounts_ = c;
        viewCountsValid_ = true;
        return c;
    }
    // One vocabulary, shared with the tab strip: ecs::model::StatusGlyph.
    using SidebarGlyph = ecs::model::StatusGlyph;
    static constexpr float kCountTextPad = 6.0f;
    // The library's own label inset, by its own name since upstream cc26cbc.
    static constexpr float kAhTextInset = afterhours::ui::kTextInset;
    // Counts wear the code face, because the library has no tabular-digit
    // feature to ask the chrome face for: a proportional 1 is narrower than
    // a 4, so ages and tallies wobbled by a point or two down columns that
    // should line up. The size goes through the mono face's own metrics, or
    // a stated 12 would draw under 12, and the call sites below measure in
    // this same face rather than reusing a proportional advance.
    static float count_font_px() {
        return theme::type::mono_chrome_points(theme::type::CHROME_BODY_PT);
    }
    static constexpr float kBadgeD = 17.0f;
    static float badge_font_px() { return count_font_px(); }
    static constexpr float kBadgeLift = 2.0f;
    static constexpr float kBadgePadX = 5.0f;
    // One attention pill, one size. The rail used to draw a smaller badge
    // than the expanded row, which read as two designs for one count; both
    // now price the same 12pt semibold mono digits in the same pill, so a
    // digit is a 17pt circle and a longer count keeps its 5pt sides.
    static float badge_width(const std::string& text) {
        if (text.size() <= 1) return kBadgeD;
        return std::max(kBadgeD, std::ceil(theme::text_px_mono(text, badge_font_px(),
                                                              theme::type::EMPHASIS)) +
                                     2.0f * kBadgePadX + 2.0f);
    }

    // A count with words around it, through numeric_text: only the number
    // tokens take the code face, so "active 3" doesn't turn into code
    // wholesale. The row's left padding is the inset the one label it
    // replaces drew with, or splitting a count out would slide the line
    // five points left of its neighbours. Callers keep the whole reading as
    // the container's accessible name, because a screen reader shouldn't
    // get the fragments either.
    static ComponentConfig count_row(float width, float height) {
        return hanabi::ui::built_config(ComponentConfig{}
            .with_size(ComponentSize{pixels(width), pixels(height)})
            .with_padding(Padding{.left = pixels(kAhTextInset)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f));
    }
    // A section header's name and tally. The name is the reader's own text,
    // so it stays one chrome label whatever digits it holds, and it gives
    // way first: a long folder name used to ellipsize the count away with
    // it, which is the one part of the header a reader scans for. `tally`
    // arrives whole (" (173 of 520)") or empty where a section shows none,
    // in a row of its own so its runs can't collide with the name's slot.
    static void render_section_title(UIContext<InputAction>& ctx, Entity& row,
                                     const std::string& name,
                                     const std::string& tally, float width,
                                     float height, theme::Color ink);
    static float view_label_px() { return theme::type::CHROME_BODY; }
    static constexpr float kViewIconPx = 14.0f;
    static constexpr float kViewLabelGap = 10.0f;
    static float views_head_px() { return theme::type::LABEL; }
    static float search_px() { return theme::type::ROW; }

    static SidebarGlyph sidebar_glyph(const api::SessionSummary& s) {
        return ecs::model::status_glyph(s);
    }

    // The reader's row-mark choices, gathered once per row so the draw and
    // the width budget below can't read different answers.
    static model::RowMarkChoices row_mark_choices() {
        const Settings& s = Settings::get();
        return {s.get_mark_status(),          s.get_mark_pin(),
                s.get_mark_muted_bell(),      s.get_mark_archive(),
                s.get_mark_last_updated(),    s.get_mark_subagent_total(),
                s.get_mark_working_subagents()};
    }

    static theme::Color mark_color(SidebarGlyph glyph) {
        return hanabi::status_mark::color_for(glyph);
    }

    // The mute mark: a small ring with a slash through it, the universal
    // "silenced". The icon atlas has no bell (see the smart-view note below),
    // and an emoji bell is not in the UI font, so it is drawn from primitives.
    static void draw_mute_mark(RectangleType rect, theme::Color c) {
        // Sits toward the slot's right with a gap before the star, matching how
        // the star insets itself from the timestamp.
        const float cx = rect.x + rect.width - hanabi::viewport::px(12.0f);
        const float cy = rect.y + rect.height * 0.5f - hanabi::viewport::px(1.0f);
        const float r = hanabi::viewport::px(5.0f);
        afterhours::draw_circle_lines(static_cast<int>(cx),
                                      static_cast<int>(cy), r, c);
        const float d = r * 0.72f;
        afterhours::draw_line_ex(afterhours::vec2{cx - d, cy + d},
                                 afterhours::vec2{cx + d, cy - d},
                                 hanabi::viewport::px(1.5f), c);
    }

    // The mark's ink lives in src/ui/status_mark.h so the tab strip draws the
    // same picture from the same source rather than a second copy of it.
    static void draw_mark(RectangleType rect, SidebarGlyph glyph,
                          theme::Color bg, bool failed = false,
                          const hanabi::faces::Moment& moment = {}) {
        hanabi::status_mark::draw(rect, glyph, bg, failed, moment);
    }


    // The panel and footer glyphs the icon atlas doesn't carry, drawn from
    // primitives at the reference's slots. The atlas is Lucide; the
    // reference names system glyphs, and slots, sizes and tints are the
    // exact targets here while outlines are the closest honest drawing.
    // `bg` is the ground behind the glyph, which a crescent needs.
    static void draw_sidebar_glyph(std::string_view name, RectangleType rect,
                                   theme::Color c, theme::Color bg, float px = 14.0f);

    static const char* panel_glyph(const std::string& id) {
        if (id == "home") return "home";
        if (id == "settings") return "gear";
        if (id == "blocked") return "hand";
        if (id == "review") return "check_circle";
        if (id == "pinned") return "pin";
        if (id == "archived") return "archive";
        if (id == "snoozed") return "moon";
        if (id == "automations") return "gears";
        if (id == "artifacts") return "doc";
        if (id == "spaces") return "people";
        return "sliders";
    }

    model::VisibilityRules visibility_rules(const AppComponent& app) const {
        model::VisibilityRules rules;
        rules.showHidden = Settings::get().get_show_hidden_sessions();
        rules.hidePattern = Settings::get().get_hide_sessions_matching();
        rules.showAutomation = app.showAutomation;
        return rules;
    }

    // ---- Faces row moments (ui/face_marks.h; the reference's SessionRowView,
    // D123456789 / D123456789): the finish wave, thinking, stale. Only a row
    // being drawn has a memory, as only a row on screen has a SwiftUI @State:
    // a row scrolled away and back starts fresh and never waves late.
    struct RowPhaseMemo {
        hanabi::faces::RunPhase phase;
        double waveStart = -1.0;
        unsigned seen = 0;
    };
    std::unordered_map<std::string, RowPhaseMemo> rowPhases_;
    unsigned rowPhaseFrame_ = 1;

    void sweep_row_phases() {
        if (!hanabi::status_mark::faces_on()) {
            if (!rowPhases_.empty()) rowPhases_.clear();
            return;
        }
        ++rowPhaseFrame_;
        for (auto it = rowPhases_.begin(); it != rowPhases_.end();)
            if (it->second.seen + 1 < rowPhaseFrame_) {
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
                hanabi::status_mark::row_marks_seen().erase(it->first);  // not drawn: nothing seen
#endif
                it = rowPhases_.erase(it);
            } else {
                ++it;
            }
    }

    hanabi::faces::Moment row_moment(const api::SessionSummary& s, SidebarGlyph glyph, bool failed) {
        namespace m3 = hanabi::faces;
        if (!hanabi::status_mark::faces_on()) return {};
        // The row's OWN run (never a child's: the last event is its own clock).
        const bool runOpen = s.state == api::ThreadState::Running || s.state == api::ThreadState::Working;
        const m3::RunPhase now{glyph, runOpen};
        const double clock = hanabi::status_mark::faces_motion().clock;
        RowPhaseMemo& memo = rowPhases_[s.id];
        if (memo.seen != 0 && memo.phase != now)
            // Only a real finish waves; anything else clears a wave in progress.
            memo.waveStart = m3::finishes(memo.phase, now) ? clock : -1.0;
        memo.phase = now;
        memo.seen = rowPhaseFrame_;
        m3::Moment mo;
        if (memo.waveStart >= 0.0) {
            const double t = clock - memo.waveStart;
            if (t < m3::anim(m3::Animation::Wave).duration) {
                mo.finishing = true;
                mo.finishSince = static_cast<float>(t);
            } else {
                memo.waveStart = -1.0;
            }
        }
        const std::int64_t lastEventMs = s.last_event_unix_ms.value_or(s.updated_at * 1000);
        const std::int64_t nowMs = static_cast<std::int64_t>(std::time(nullptr)) * 1000;
        mo.thinking = m3::thinking_now(glyph, runOpen, lastEventMs, nowMs);
        mo.stale = m3::stale_now(glyph, lastEventMs, nowMs);
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
        if (const auto mk = m3::mark_for(glyph, failed, mo)) {
            const auto& motion = hanabi::status_mark::faces_motion();
            hanabi::status_mark::row_marks_seen()[s.id] = {
                *mk, m3::plays(*mk, motion.reduceMotion, motion.appActive, motion.windowVisible)};
        }
#else
        (void)failed;
#endif
        return mo;
    }

    // ---- Blocked smart-view nav icon (defect #5) ----
    // A warning-triangle glyph (outlined up-triangle + centered "bang"),
    // centered in the icon slot at `px` size. Used for the Blocked smart view
    // instead of the Lucide "blocked" no-entry sprite so the nav reads as
    // "attention / waiting on you" rather than "forbidden". Drawn (not
    // atlased) because the atlas has no waiting/attention glyph; it reuses the
    // per-row Blocked triangle's shape so the view + its rows match.
    static void draw_attention_icon(RectangleType rect, theme::Color c,
                                    float px) {
        const float cx = rect.x + rect.width * 0.5f;
        const float cy = rect.y + rect.height * 0.5f;
        const float dp = hanabi::viewport::px(px);
        const float hw = dp * 0.5f;          // half-width of the triangle base
        const float hh = dp * 0.44f;         // half-height (apex above center)
        const afterhours::vec2 apex{cx, cy - hh};
        const afterhours::vec2 bl{cx - hw, cy + hh};
        const afterhours::vec2 br{cx + hw, cy + hh};
        // Outlined triangle (3 stroked edges) so it reads as a warning sign,
        // not a solid alert. ~1.4px stroke matches the Lucide line weight.
        const float t = hanabi::viewport::px(1.4f);
        afterhours::draw_line_ex(apex, bl, t, c);
        afterhours::draw_line_ex(bl, br, t, c);
        afterhours::draw_line_ex(br, apex, t, c);
        // Exclamation "bang": a short vertical stroke + a dot below it,
        // centered in the triangle body.
        const float bangTop = cy - hh * 0.15f;
        const float bangBot = cy + hh * 0.42f;
        afterhours::draw_line_ex(afterhours::vec2{cx, bangTop},
                                 afterhours::vec2{cx, bangBot}, t, c);
        afterhours::draw_circle_v(afterhours::vec2{cx, cy + hh * 0.72f},
                                  t * 0.7f, c);
    }

    // ---- pointer-only activation ----
    // afterhours fires a focused element's click listener on Enter as well as
    // on a mouse click (systems.h: `has_focus(id) && pressed(WidgetPress)`),
    // and there is no click-activation mode that means "mouse only". The
    // window's initial focus lands on the first focusable element, which — now
    // that the sidebar opens with its rows rather than a header of buttons — is
    // the first view row. Enter would therefore switch the view out from under
    // the very keystroke the main pane's list cursor uses to OPEN a row.
    //
    // Taking the rows out of the tab order instead (`with_skip_tabbing`) is
    // worse: focus then lands on the search field, which silently swallows
    // every keystroke and the arrow keys with it. So the rows stay focusable
    // and the keystroke is filtered here. (FRICTION_LOG / gap #72 -- which is
    // the ring-at-rest premise only; the Enter collision it causes is ours.)
    static bool right_pressed_in(UIContext<InputAction>& ctx, const AppComponent& app, Entity& e) {
        if (!ctx.mouse.right_just_pressed) return false;
        if (app.rowMenuOpen || app.messageMenuOpen || app.paletteOpen || app.renameOpen ||             app.companionCovers || app.showShortcuts || app.showBugReport)
            return false;
        return pointer_in(ctx, e);
    }
    // This frame's pointer against last frame's rect, which is the rect
    // the reader is actually aiming at. Hot hasn't resolved while anything
    // builds, so this is the only current-frame answer a row can get.
    static bool pointer_in(UIContext<InputAction>& ctx, Entity& e) {
        if (!e.has<afterhours::ui::UIComponent>()) return false;
        const RectangleType r = afterhours::ui::detail::apply_ancestor_transform(
            e, e.get<afterhours::ui::UIComponent>().rect());
        return r.width > 0 && r.height > 0 && ctx.mouse.pos.x >= r.x &&
               ctx.mouse.pos.x < r.x + r.width && ctx.mouse.pos.y >= r.y &&
               ctx.mouse.pos.y < r.y + r.height;
    }
    static bool pointer_click(UIContext<InputAction>& ctx, Entity& e) {
        if (!e.get<afterhours::ui::HasClickListener>().down) return false;
        // "Was the pointer on it" is the only reliable read: the listener can
        // fire a frame after the key that caused it, so testing the Enter key
        // here misses it. A mouse edge ON THIS WIDGET is required as well,
        // and it is always last frame's, because HandleClicks runs after
        // layout and this read happens while the next frame builds. This
        // frame's edge must not stand in for it: hot hasn't been resolved
        // yet while anything builds, so mouse_in_subtree reads ROOT and
        // answers no -- which is how a tap whose press and release the
        // click latch presented on consecutive frames lost a
        // press-activated row, while a held click with a frame in between
        // worked. A keyboard fire has no edge last frame; a row that
        // re-layout slid under the pointer after another widget's click
        // was not hot at that edge.
        const PointerState& ps = pointer_state();
        return ps.edge_last_frame && ps.edge_hot != -1 &&
               ctx.contains_in_subtree(e.id, ps.edge_hot);
    }

    // ---- generic column spacer ----
    // afterhours has no margin between column children and no way to say "the
    // next child starts 4px lower", so every measured gap in the reference app layout
    // is an empty div that exists only to occupy height.
    // The same idea one axis over, for a Row: afterhours has no margin between
    // row children either, so a measured horizontal gap is an empty div.
    void spacer_x(UIContext<InputAction>& ctx, Entity& parent, int id,
                  float w) {
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(1)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sb_spacer_x"));
    }

    void spacer(UIContext<InputAction>& ctx, Entity& parent, int id, float h) {
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sb_spacer"));
    }

    // ---- the hairline under the views block ----
    // The reference app puts a 1px rule at y=263, three px under the last view row.
    void section_rule(UIContext<InputAction>& ctx, Entity& parent) {
        spacer(ctx, parent, 10, kSbRuleH);
    }

    // ---- header / title bar ----
    // UNFOLDED: there is no header. The reference app's sidebar opens with bare window
    // colour where the OS traffic lights sit, and its first content is the
    // VIEWS strip. hanabi runs in a standard NSWindow, so the real dots are
    // drawn by the OS in that band — we reserve the height and draw nothing
    // (faux dots would double them in the shipping app; they are simply absent
    // from a headless capture, which is the one place they can't be matched).
    //
    // The three affordances the old brand row carried are not lost: the
    // collapse toggle moves to the VIEWS strip's right edge, and New task +
    // Settings move to the footer, where the reference app keeps its own icon cluster.
    //
    // FOLDED: unchanged — the thin rail keeps its single expand toggle.
    void render_header(UIContext<InputAction>& ctx, Entity& parent,
                       LayoutComponent& layout, AppComponent& app, bool folded);

    // Whether this sidebar is wide enough to leave the sheet a readable
    // column beside it. Mirrors the sheet's own rule; below it the sheet draws
    // its own pane list and owns the window.
    static bool hosts_settings(float) {
        // Settings keeps its pane list inside its own pane now, the way
        // the reference's captures draw it. The sidebar stays whole
        // beside an open Settings tab, shelf and list both, because
        // that list is how a reader gets back to a conversation.
        return false;
    }

    // "Search settings", in the sidebar under the shelf and above the pane
    // list -- where the reference draws it (SidebarColumn, captured at
    // bffecaf6) -- rather than at the top of the content pane. Same chrome
    // as the conversation search below it in the normal column, bound to
    // the settings query; the sheet learns the field's id through
    // hosted_search_field() and keeps routing Down/Enter as before.
    void render_settings_search(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, float panelW);

    void settings_header(UIContext<InputAction>& ctx, Entity& parent,
                         float width) {
        div(ctx, mk(parent, 2),
            ComponentConfig{}
                .with_label("SETTINGS")
                .with_size(ComponentSize{pixels(width - kSbInset),
                                         pixels(kSbStripH)})
                .with_margin(Margin{.left = pixels(kSbInset)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::MICRO)
                .with_letter_spacing(0.8f)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("sb_settings_header"));
    }

    // ---- footer ----
    // Version string left, three small actions right, over a 1px rule. Drawn
    // ABSOLUTELY at the sidebar's bottom rather than as the column's last
    // child: the scroll panel above it is sized in pixels, and a flow child
    // after it would be pushed off the bottom by a single px of rounding.
    //
    // The footer's BLIT ink stays `text_faint`, and that is a MEASURED
    // decision rather than the absence of one. Its TEXT does not -- see the
    // version label below.
    //
    // The reference app gives the version label and all three glyph buttons one token
    // (`SidebarColumn.sidebarFooter` -> `the reference appTheme.Chrome.mutedText`), and on
    // the indigo theme the reference was shot in that token is (140,140,166)
    // (`Models.swift:593`; the HTTP backend is `defaultValue` and its headerBg is the
    // (23,23,35) the frame paints). hanabi's nearest token is `text_secondary`
    // (142,142,154), two units off in luminance -- so the obvious move is to
    // use it for the lot, and it makes the footer WORSE: 4.08% -> 4.58%.
    //
    // The reason is that a colour constant is not what lands on screen. Over
    // this footer's ink the reference's mean (pixel - background) is 54.8 and
    // its brightest sample is 119 above background; hanabi's sprite blits
    // reach full coverage, so setting (142,142,154) puts hanabi's brightest at
    // 139 -- overshooting the reference by more than `text_faint` (100,100,112)
    // undershoots it. The reference app's 9pt/10pt SF Symbols never get to their own
    // colour; hanabi's blits do.
    //
    // Swept analytically across the whole plausible range (recolouring the ink
    // by its recovered per-pixel coverage, which is exact for a blend), the
    // BEST single colour available scores 4.32% against text_faint's 4.44% in
    // the same harness -- 0.11 points for the whole axis, because what
    // actually costs is that two of the three glyphs are different ICONS (see
    // REFERENCE.md, "The sidebar footer's three buttons").
    //
    // `feat/vis-footer` re-ran that sweep PER ELEMENT, which is the part the
    // average hid. The blits are monotonically worse at every ink above
    // text_faint -- including the gear, the one glyph whose shape matches, so
    // this is a real property of a blit and not the two mismatched icons
    // hiding a colour gap:
    //
    //     ink                       plus  search  gear
    //     text_faint  (100,100,112)   76      77    37
    //     mutedText   (140,140,166)   79      84    68
    //
    // The 11px TEXT runs the other way and gets its own constant, one line
    // per element, which is the smart-view row's two-ink rule arriving in this
    // band. An eleventh palette token to buy a tenth of a point is still not a
    // trade; two existing tokens for two different kinds of ink is.

    // Test-only (HANABI_FOCUS_AUDIT=1): name the widget wearing the ring.
    //
    // "Does the ring appear" and "does the ring MOVE" are different questions,
    // and the second is the one Tab exists for — process_tabbing was
    // unreachable for want of a WidgetNext binding, so the ring used to sit on
    // whatever try_to_grab parked focus on at startup and never leave.
    //
    // The focusable thing is the row CONTAINER and the container holds no text
    // of its own; the label is a child. So this reports the first labelled
    // descendant, which is also the only answer with a meaning outside the
    // widget tree — it is what a screen reader would announce. Not the entity
    // id, which is allocation order, and not the debug name, which is
    // "smart_item" for every row in the list.
    static std::string focus_target_text(afterhours::EntityID id) {
        const auto opt = afterhours::ui::UICollectionHolder::getEntityForID(id);
        if (!opt.valid()) return "";
        const Entity& e = opt.asE();
        if (e.has<afterhours::ui::HasLabel>()) {
            const std::string& text =
                e.get<afterhours::ui::HasLabel>().label;
            // Non-BLANK, not non-empty: a row's first labelled child is its
            // glyph slot, whose label is a single space, and taking that as
            // the answer reported every row as " ".
            if (text.find_first_not_of(" \t") != std::string::npos)
                return " " + text;
        }
        if (!e.has<afterhours::ui::UIComponent>()) return "";
        for (afterhours::EntityID child :
             e.get<afterhours::ui::UIComponent>().children) {
            const std::string found = focus_target_text(child);
            if (!found.empty()) return found;
        }
        return "";
    }

    // "Update ready" (the reference's 0.8.9 update strip; reference_gaps.md
    // D44): one line above the footer while a newer build sits on disk, with
    // Restart (quits and opens the new build) and Later (hides it for THAT
    // build; a newer one shows again). Single line, no icon.
    static constexpr float kUpdateStripH = 28.0f;
    static float update_strip_h(const AppComponent& app) {
        return app.updatePending ? kUpdateStripH : 0.0f;
    }
    void render_update_strip(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app,
                             const LayoutComponent::Rect& r);

    void render_footer(UIContext<InputAction>& ctx, Entity& parent,
                       AppComponent& app, const LayoutComponent::Rect& r);

    // The single hairline parting the sidebar from the main pane.
    //
    // On the reference it is ONE pixel at x=279 running the full window height
    // — over the tab strip above and over the footer below, not just beside the
    // list — and it is the LAST column of the 280-wide sidebar rather than a
    // column carved out between the two panes (the main pane still starts at
    // x=280). afterhours has no border-right that can outlive its own panel's
    // clip rect, and LayoutComponent's rects are consumed by four systems, so a
    // 1px-wide absolutely-positioned div on its own render layer is the way to
    // get one continuous rule instead of three segments that have to agree.
    void render_rail_divider(UIContext<InputAction>& ctx, Entity& uiRoot,
                             LayoutComponent& layout) {
        const float h =
            hanabi::viewport::height();
        const float x = layout.sidebar.x + layout.sidebar.width - 1.0f;
        div(ctx, mk(uiRoot, 1900),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(1), pixels(h)})
                .with_absolute_position()
                .with_translate(x, 0.0f)
                .with_custom_background(theme::chrome::divider())
                .with_roundness(0.0f)
                // Above the status bar (5) and the tab strip (6) so the rule is
                // unbroken top to bottom; below the row menu (kMenuLayer).
                .with_render_layer(7)
                .with_debug_name("sidebar_rail_divider"));
    }

    static ComponentConfig icon_btn(const std::string& label) {
        return hanabi::ui::built_config(ComponentConfig{}
            .with_label(label)
            .with_size(ComponentSize{pixels(26), pixels(26)})
            .with_transparent_bg()
            .with_custom_hover_bg(theme::row_hover_wash())
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(FontSize::Medium)
            .with_alignment(TextAlignment::Center)
            .with_justify_content(JustifyContent::Center)
            .with_align_items(AlignItems::Center)
            .with_click_activation(ClickActivationMode::Press)
            .with_roundness(0.3f));
    }

    // Sprite-icon button: a consistent 28x28 chrome button (equal hit-box for
    // every title-bar action) that blits the Lucide atlas sprite `name`
    // (tinted) via on_draw_fg, keeping the widget label empty. `fallback_glyph`
    // is the legacy unicode text drawn only if the atlas fails to load. Routed
    // through icons::draw_fg so a future icon-source swap is localized.
    static ComponentConfig icon_btn_sprite(const std::string& name,
                                           const std::string& fallback_glyph) {
        return hanabi::ui::built_config(ComponentConfig{}

            .with_size(ComponentSize{pixels(28), pixels(28)})
            .with_transparent_bg()
            .with_custom_hover_bg(theme::row_hover_wash())
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_roundness(0.3f)
            .with_on_draw_fg(hanabi::icons::draw_fg(
                name, fallback_glyph, theme::text_secondary(), 16.0f)));
    }

    // ---- search (unfolded only) ----
    // Measured: the field is x=9..248 (240 wide, 26 tall) at y=270..295, with a
    // filter icon OUTSIDE it whose glyph sits at x=260..273. The field is an
    // OUTLINE on the window colour, not a filled pill — the reference app fills almost
    // nothing (see REFERENCE_SPEC).
    //
    // afterhours has NO flex-grow (afterhours_gaps.md #18): a percent(1.0f)
    // child means 100% of the PARENT width, so a percent text field next to
    // fixed siblings overflows the row every frame. Every column here is
    // therefore sized in PIXELS off panelW.
    void render_bulk_bar(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app, float panelW);

    void render_bulk_move_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app);
    void render_bulk_triage_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app);

    void render_search(UIContext<InputAction>& ctx, Entity& parent,
                       AppComponent& app, float panelW);

    // ---- smart views ----
    // The reference app's order, measured: Home, Settings, Blocked, Review, Pinned,
    // Archived, on a 32px pitch starting at y=68. "Settings" is not a view —
    // it opens the settings sheet, which is where the removed brand row's gear
    // went. "Pinned" is the star feature renamed: same flag, same settings key.
    // The view row that reads as selected. hanabi flips app.view to Chat when a
    // thread is open, which leaves the sidebar with NO selection at all — the
    // reference keeps the list you came from lit while its thread is on screen,
    // so the sidebar always says where you are. Sidebar-local: the app's view
    // state is untouched, this only decides which row draws lit.
    SmartView lit_view(const AppComponent& app) {
        if (app.view != SmartView::Chat) lastListView_ = app.view;
        // With the Settings surface up, the Settings ROW is what is lit and
        // no view row is: two lit rows would say the reader is in two
        // places. `Chat` is never a shelf row, so returning it lights none.
        if (app.showSettings) return SmartView::Chat;
        return lastListView_;
    }
    SmartView lastListView_ = SmartView::Home;

    // Group-membership scratch reused sequentially across groups. render_folder
    // consumes it synchronously before the next group recollects it.
    std::vector<const api::SessionSummary*> members_;
    std::unordered_map<std::string, hanabi::sidebar_hysteresis::Memory> hysteresis_;
    // The catch-all split into the reference's two sections. Scratch, reused
    // every frame like members_, so the split costs no allocation.
    std::vector<const api::SessionSummary*> pinnedMembers_;
    std::vector<const api::SessionSummary*> recentMembers_;
    model::SidebarBuckets buckets_;
    // Catalog answers the sidebar used to recompute every frame. Hooks'
    // revision covers the content index, Spaces, children, read state and
    // the calendar day; shelves compare whole, so editing a view cannot
    // leave yesterday's count or section behind.
    struct SavedCacheKey {
        std::uint64_t catalog = 0;
        std::string hooks;
        std::vector<hanabi::views::SavedView> shelves;
        bool valid = false;
        bool matches(std::uint64_t c, const std::string& h,
                     const std::vector<hanabi::views::SavedView>& v) const {
            return valid && catalog == c && hooks == h && shelves == v;
        }
        void store(std::uint64_t c, const std::string& h,
                   const std::vector<hanabi::views::SavedView>& v) {
            catalog = c; hooks = h; shelves = v; valid = true;
        }
    };
    SavedCacheKey savedMenuKey_;
    std::unordered_map<std::string, int> savedMenuCounts_;
    struct SavedSectionAnswer {
        std::string id;
        std::vector<const api::SessionSummary*> rows;
        int unread = 0;
    };
    SavedCacheKey savedSectionKey_;
    std::vector<SavedSectionAnswer> savedSections_;
    std::deque<api::SessionSummary> savedCold_;
    mutable std::uint64_t viewCountsRevision_ = 0;
    mutable std::set<std::string> viewCountsSnoozed_;
    mutable hanabi::settlement::Inputs viewCountsSettlement_;
    mutable model::VisibilityRules viewCountsRules_;
    mutable ViewCounts viewCounts_;
    mutable bool viewCountsValid_ = false;
    // One scroll entity serves every panel, saved view and the sub-agent
    // list, so the memory keys the offset by which list is showing --
    // the same rule the digest screens needed before panels replaced them.
    hanabi::ui::ScrollMemory listScroll_;
    static int list_scroll_key(const AppComponent& app) {
        std::string key = app.subagentSidebarOpen
                              ? "subagents"
                              : !app.savedViewId.empty() ? "view:" + app.savedViewId
                                                         : "panel:" + app.sidebarPanel;
        std::size_t h = std::hash<std::string>{}(key);
        return static_cast<int>(h & 0x3fffffffU);
    }
    // The folded rail (iss-xxxx): its dots, scroll, hover card, and the
    // card's last-sent line.
    std::vector<std::string> railSessions_;
    std::uint64_t railRevision_ = 0;
    bool railShowAuto_ = false;
    hanabi::settlement::Inputs railSettlement_;
    rail::Scroll railScroll_;
    RectangleType railViewRect_{};
    rail::Hover railHover_;
    double railClock_ = 0.0;
    bool focusSearchNext_ = false;
    std::string searchQueryWas_;
    int sectionTotalBefore_ = -1;
    std::optional<hanabi::search::Snippet> snippet_;
    enum class PeekState { Loading, Found, None };
    std::string railPeekId_;
    std::int64_t railPeekStamp_ = 0;
    PeekState railPeekState_ = PeekState::Loading;
    std::string railPeekText_;
    bool railPeekWanted_ = false;
    std::future<std::optional<api::Session>> railPeekFuture_;
    std::string railPeekFutureId_;
    std::uint64_t railPeekEpoch_ = 0;
    model::ChildIndex childIndex_;
    std::vector<const api::SessionSummary*> subagentMembers_;
    std::deque<api::SessionSummary> subagentCold_;
    std::vector<const api::SessionSummary*> subagentAll_;
    std::uint64_t subagentAllRevision_ = 0;
    // The held order of the sub-agent list and what it was computed for.
    struct SubagentOrderKey {
        std::uint64_t revision = ~0ull;
        std::string query;
        std::int64_t bucket = -1;
        bool operator==(const SubagentOrderKey&) const = default;
    };
    SubagentOrderKey subagentOrderKey_;
    std::vector<const api::SessionSummary*> subagentOrdered_;
    std::vector<std::string> folderNames_;
    std::map<std::string, int> folderBases_;
    int nextFolderBase_ = 1000000;
    // Buffer for more_key(); see the note there.
    std::string moreKeyScratch_;
    std::string snippetScratch_;
    std::string queryLower_;
    // What the last rendered group drew, and out of how many. Test-only
    // (HANABI_ROW_AUDIT=1) -- read by the label at the foot of the panel.
    int rowsRendered_ = 0;
    int rowsMatched_ = 0;
    int rowsFirst_ = 0;
    float listContentY_ = 0.0f;
    int listRowIndex_ = 0;
    bool auditFirstSet_ = false;
    // Whether buckets_ answers for this frame. The sub-agent list doesn't
    // carve it, and last frame's chat sections must not measure or draw
    // over that mode.
    bool listCarved_ = false;
    // The scroller a live row drag is inside, for its drop line. A chat
    // band is above the list, so clamping every drag to the list would
    // paint its line somewhere the row can't land.
    float dragClipTop_ = 0.0f;
    float dragClipH_ = 0.0f;
    std::unordered_map<std::string, int> sectionPages_;

    std::string rebuild_list_buckets(AppComponent& app, const std::string& q);

    // The locked panels, in the store's order. A panel click carves the
    // list below it and leaves the main pane where it was, except the rows
    // that are boards: Settings and Spaces open a tab, and Spaces draws
    // only while the Spaces list actually holds one.
    void render_smart_views(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, bool folded, float panelW) {
         const auto snoozed = parked_snoozes(app);
        const ViewCounts counts = view_counts(app, snoozed);
        auto container = div(ctx, mk(parent, 3),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(folded ? 8.0f : kSbViewsTopPad)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("smart_views"));
        int idx = 1;
        for (const auto& v : Settings::get().saved_views().shelves()) {
            if (!v.builtIn || !panel_draws(app, v.id)) continue;
            const int count = v.id == "home" ? counts.home
                              : v.id == "blocked" ? counts.blocked
                              : v.id == "review"  ? counts.review
                                                  : -1;
            panel_item(ctx, container.ent(), idx++, v, count, app, folded, panelW);
        }
        if (!folded) render_hidden_line(ctx, container.ent(), app, panelW);
    }

    void panel_item(UIContext<InputAction>& ctx, Entity& parent, int idx,
                    const hanabi::views::SavedView& v, int count,
                    AppComponent& app, bool folded, float panelW);

    // "N hidden" with Manage, whenever a non-custom panel isn't on screen.
    void render_hidden_line(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float panelW);

    std::vector<std::pair<std::string, std::string>> multiplex_groups(
        const AppComponent& app) const {
        std::vector<std::pair<std::string, std::string>> out;
        const auto* window = app.layoutDocument.live_window();
        if (window == nullptr) return out;
        for (const auto* node :
             model::layout_nodes_of(window->root, model::LayoutNode::Kind::Group))
            out.emplace_back(node->id,
                             node->name.empty() ? "Multiplex view" : node->name);
        return out;
    }

    float multiplex_height(const AppComponent& app) const {
        const std::size_t n = multiplex_groups(app).size();
        if (n == 0) return 0.0f;
        // A header and its rows, scrolling in its own bounded scroller past
        // eight rows and capped at 224.
        return kSbSectionH +
               std::min(kSbBandScrollH, static_cast<float>(n) * kRowHeight) + 4.0f;
    }

    void render_multiplexes(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float panelW);

    // The native chat sections the carve filed, drawn in the band under
    // Multiplexes. They're ordinary folders in every way that matters --
    // the same header with its +, the same rows, the same menu -- and
    // only their placement differs, which is why render_folder takes it
    // as an argument instead of this growing a second row renderer.
    static float band_rows_h(std::size_t rows) {
        return std::min(kSbBandScrollH,
                        static_cast<float>(rows) * kRowHeight);
    }

    float chat_sections_height(const AppComponent& app) const {
        if (!listCarved_) return 0.0f;
        float h = 0.0f;
        for (const auto& section : buckets_.sections()) {
            if (!model::is_chat_section(section.key)) continue;
            h += kSbSectionH + 4.0f;
            // A query unfolds sections without touching the stored fold,
            // and a query of spaces still leaves the band up.
            if (app.searchQuery.empty() &&
                app.collapsedFolders.count(section.key) != 0)
                continue;
            if (section.members.empty()) {
                if (!section.emptyNote.empty()) h += 36.0f;
            } else {
                h += band_rows_h(section.members.size());
            }
        }
        return h;
    }

    int render_chat_sections(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app, const std::string& q,
                             float panelW);

    // One section per configured web panel, with a row per link and one
    // row for a panel that names no links. It copies MULTIPLEXES rather
    // than the shelf on purpose: a short configured list wants a band, a
    // capped scroller and rows, and none of the shelf's hiding, reordering
    // or counts.
    static std::size_t web_panel_rows(const api::WebPanel& panel) {
        return std::max<std::size_t>(1, panel.links.size());
    }

    // A web panel and a chat provider sharing an id are one service
    // configured twice, usually because the page came first. The native
    // chats win the spot -- two identical headings, one of them holding
    // links to the conversations the other one lists, helps nobody.
    // Only the sidebar row goes: a tab already open still finds its
    // panel by id and keeps working.
    static bool web_panel_yielded(const AppComponent& app,
                                  const api::WebPanel& panel) {
        return app.backendSettings.chat_provider(panel.id) != nullptr;
    }

    float web_panels_height(const AppComponent& app) const {
        float h = 0.0f;
        for (const api::WebPanel& panel : app.backendSettings.web_panels) {
            if (web_panel_yielded(app, panel)) continue;
            h += kSbSectionH +
                 std::min(kSbBandScrollH, static_cast<float>(web_panel_rows(panel)) *
                                       kRowHeight) +
                 4.0f;
        }
        return h;
    }

    void render_web_panels(UIContext<InputAction>& ctx, Entity& parent,
                           AppComponent& app, float panelW);

    // Saved views and the one Filter button, on their own row: a plate of
    // muted text at 10% with a hairline, 28 tall, 6 between them.
    void render_saved_views_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, float panelW);

    // Distinct filters in force: typed tokens, a last-active choice, a lit
    // view's attention, and only-ungrouped. Grouping and sorting don't
    // count, because they aren't filters.
    static int filter_count(const AppComponent& app) {
        int n = hanabi::sidebar_query::parse(
                    app.searchQuery,
                    static_cast<std::int64_t>(std::time(nullptr)),
                    hanabi::sidebar_query::Availability::in_this_client())
                    .filter_count();
        if (Settings::get().get_only_ungrouped()) ++n;
        if (!app.savedViewId.empty())
            if (const auto* v = Settings::get().saved_views().find(app.savedViewId);
                v != nullptr) {
                if (v->attention != hanabi::views::Attention::Any) ++n;
                n += hanabi::sidebar_query::parse(
                         v->query, static_cast<std::int64_t>(std::time(nullptr)),
                         hanabi::sidebar_query::Availability::in_this_client())
                         .filter_count();
            }
        return n;
    }

    float failure_height(const AppComponent& app) const {
        return app.listError.empty() ? 0.0f : 64.0f;
    }

    // A catalog failure is a danger banner card with Retry at the right,
    // not red words with no card and no way to act on them.
    void render_catalog_failure(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, float panelW);

    static int panel_count(const AppComponent& app) {
        int panels = 0;
        for (const auto& v : Settings::get().saved_views().shelves())
            if (v.builtIn && panel_draws(app, v.id)) ++panels;
        return panels;
    }

    // The fixed column above the list, measured from what's really there.
    float measure_column(const AppComponent& app, bool settingsMode) {
        const int panels = panel_count(app);
        const bool searching =
            !settingsMode &&
            app.searchQuery.find_first_not_of(" \t") != std::string::npos;
        float h = kSbTitlebarH + kSbSearchH;
        if (!searching) {
            h += kSbViewsTopPad + static_cast<float>(panels) * kSbViewRowH;
            if (!Settings::get().saved_views().hidden_panels().empty()) h += kSbHiddenH;
        }
        if (settingsMode) return h + kSbListGap;
        h += (searching ? 0.0f : multiplex_height(app) + chat_sections_height(app) +
                     web_panels_height(app)) +
             kSbSavedH +
             failure_height(app) + kSbListGap;
        return h;
    }

    static std::string section_display_name(const AppComponent& app, const std::string& key) {
        if (model::is_web_folder_section(key)) {
            if (const auto* f = app.webFolders.find(key.substr(7))) return f->name;
            return "Folder";
        }
        // Group by Origin: the heading IS the origin term, the same word the
        // web's origin: search takes.
        if (model::is_origin_section(key)) return key.substr(7);
        if (model::is_node_section(key)) {
            const std::string node = key.substr(5);
            return node.empty() ? std::string("No node") : node;
        }
        if (!model::is_space_section(key)) return folder_display_name(key);
        const std::string id = key.substr(6);
        for (const auto& sp : app.spaces)
            if (sp.id == id) return sp.name.empty() ? std::string("Space") : sp.name;
        return "Space";
    }

    static std::string folder_display_name(const std::string& folder) {
        size_t end = folder.size();
        while (end > 0 && (folder[end - 1] == '/' || folder[end - 1] == '\\'))
            --end;
        if (end == 0) return folder;
        const size_t slash = folder.find_last_of("/\\", end - 1);
        return folder.substr(slash == std::string::npos ? 0 : slash + 1,
                             end - (slash == std::string::npos ? 0 : slash + 1));
    }

    int folder_base(const std::string& key) {
        const auto [it, inserted] = folderBases_.emplace(key, nextFolderBase_);
        if (inserted) nextFolderBase_ += 1000;
        return it->second;
    }

    // Which rendered GROUP a session belongs to — the key its manual row order
    // is filed under. A named folder is its own group; everything else lands in
    // the headerless catch-all, which renders under the "recent" key.
    std::string group_key_for(const api::SessionSummary& s) {
        for (const auto& section : buckets_.sections())
            for (const auto* m : section.members)
                if (m->id == s.id) return section.key;
        return "recent";
    }

    static const std::string& more_key(const std::string& key,
                                       std::string& scratch) {
        return ecs::more_key(key, scratch);
    }

    // How many of a group's `total` members will actually be rendered.
    //
    // Computed ONCE per group, in render_folder, and handed to render_group --
    // the two disagreeing would be a sidebar that sorts one prefix and renders
    // another, and the surest way for them to agree is for there to be one
    // answer rather than two derivations of it.
    int visible_limit(const AppComponent& app, const std::string& key,
                      int total, int cap) {
        // A live search used to show ALL matches uncapped, on the reasoning
        // that the filter has already narrowed the list and hiding matches
        // behind "show more" would defeat it. That reasoning holds for a query
        // that narrows to a handful and fails completely for the FIRST
        // KEYSTROKE, which narrows nothing: at a 2020-session catalog, typing
        // "r" rendered every match -- 10,615 entities and 18 ms a frame,
        // thirteen times the idle cost of the same list, and it got worse with
        // every session in the catalog.
        //
        // A search result list is a list. It gets the same cap and the same
        // "Show N more" affordance as the unfiltered one, which is what that
        // affordance is for. The count in the header is still the true number
        // of matches, so the search still ANSWERS with all of them; it just
        // does not draw all of them.
        //
        // The query is no longer an input here at all. It still force-expands
        // a COLLAPSED group (render_group_header) and that rule is still
        // right: a match must not be hidden behind a fold. A cap does not hide
        // a match, it defers it to a click.
        const bool expandedMore =
            app.collapsedFolders.count(more_key(key, moreKeyScratch_)) > 0;
        return (expandedMore || total <= cap) ? total : cap;
    }

    // ---- row virtualization ---------------------------------------------
    //
    // Which slice of a group's rows is worth BUILDING this frame.
    //
    // `visible_limit` above answers a product question -- how much of this
    // list has the user asked to see. This answers the cost question: of the
    // rows they asked for, which ones are on screen. They are different
    // numbers and the gap between them is unbounded. A person with two
    // thousand threads who clicks "Show 1962 more..." has asked for two
    // thousand rows and can see about thirteen; before this, the sidebar built
    // all two thousand, every frame, forever -- 6645 entities and 17.2 ms of
    // CPU a frame against 461 and 1.55 for the same list capped.
    //
    // Rows are a fixed kRowHeight tall, so the slice is arithmetic rather than
    // a hit test: the first row is the offset divided by the pitch. Two
    // spacers stand in for the rows that were not built, so the content height
    // -- and therefore the scrollbar, the clamp, and where a given row lands
    // -- is exactly what it would be if every row were there.
    struct RowWindow {
        int first = 0;
        int last = 0;
        float above = 0.0f;
        float below = 0.0f;
        [[nodiscard]] bool whole(int limit) const {
            return first == 0 && last == limit;
        }
    };

    // Rows kept alive on each side of the viewport.
    //
    // The build runs before autolayout and before ease_scroll, so the offset
    // read here is a frame stale by exactly the distance the easing is about
    // to travel -- which is `pending` below, and is therefore covered exactly
    // rather than guessed at. That is what lets the constant be small: it is
    // not a fling budget, it is slack against rounding and against a row that
    // is a fraction of a pitch taller than kRowHeight.
    static constexpr int kOverscanRows = 3;
    // The row ids run base+1 .. base+window, and the two spacers and the
    // "Show N more..." row sit at base+197, base+198 and base+199. A window
    // this size cannot reach them. It is also 12x the tallest sidebar anyone
    // has: 190 rows at kRowHeight is a 6080 px column.
    static constexpr int kMaxWindowRows = 190;
    static constexpr int kFlingOverscanRows = 32;

    // `rowsTop` is where this section's rows start in the scroll content.
    // Sections used to each window against the raw scroll offset as if they
    // started the list, which worked only while caps kept one section on
    // screen; uncapped Pinned, Needs you, Recents and Archived need the
    // cumulative offset or every section builds the same screenful.
    RowWindow row_window(Entity& parent, int limit, bool uniformHeight,
                         float rowsTop = 0.0f) const {
        RowWindow w;
        w.last = limit;
        if (!parent.has<afterhours::ui::HasScrollView>()) return w;
        const auto& sv = parent.get<afterhours::ui::HasScrollView>();
        const float viewH = sv.viewport_or_zero().y;
        if (viewH <= 0.0f) {
            // Frame one has no viewport yet. A bounded first screenful is
            // enough; building the lot is what a 2,000-child parent punishes.
            w.last = std::min(limit, 60);
            w.below = static_cast<float>(limit - w.last) * kRowHeight;
            return w;
        }
        const float pending =
            std::fabs(sv.scroll_target.y - sv.scroll_offset.y);
        const int overscan =
            kOverscanRows +
            std::min(kFlingOverscanRows,
                     static_cast<int>(pending / kRowHeight) + 1) +
            (uniformHeight ? 0 : 6);
        const float top = sv.scroll_offset.y - rowsTop;
        int first = static_cast<int>(std::floor(top / kRowHeight)) - overscan;
        int span = static_cast<int>(viewH / kRowHeight) + 2 + 2 * overscan;
        if (span > kMaxWindowRows) span = kMaxWindowRows;
        int last = first + span;
        first = std::clamp(first, 0, limit);
        last = std::clamp(last, first, limit);
        w.first = first;
        w.last = last;
        w.above = static_cast<float>(first) * kRowHeight;
        w.below = static_cast<float>(limit - last) * kRowHeight;
        return w;
    }

    // The stand-in for rows that were not built. One entity, the exact height
    // of the rows it replaces, so every measurement downstream of it -- the
    // scroll view's content size, the scrollbar thumb, the y a row lands at --
    // is the number it would have been.
    void render_row_spacer(UIContext<InputAction>& ctx, Entity& parent, int id,
                           float h) {
        if (h <= 0.0f) return;
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sb_row_spacer"));
    }

    // The resize handle inside the card's trailing edge: 5 of hit width, a
    // 1pt line while it's held or focused, arrows moving it 16 (64 with
    // Shift), and Home returning to 280. The width is the reader's, clamped
    // by the layout, and it persists in the layout document.
    bool resizeArmed_ = false;
    void render_resize_handle(UIContext<InputAction>& ctx, Entity& uiRoot,
                              LayoutComponent& layout, AppComponent& app);

    // Where a section stands. A band section's header is fixed and its
    // rows scroll inside their own capped scroller; it contributes
    // nothing to the main list's content height or row index.
    enum class SectionPlacement { List, Band };

    // ---- folder group ----
    // Renders a collapsible folder from the members `SidebarBuckets` filed
    // under this key in its single pass over the catalog. Returns the number
    // of chat rows actually rendered (used by the caller to drive the search
    // no-results state). `q` is the already-lowercased search query.
    //
    // `archivedStyle` is a COLOUR, not a filter. It used to select the members
    // too (`match = is_archived(s)`), and renaming it is how a future caller
    // finds that out before passing true and getting whatever bucket it was
    // handed.
    int render_folder(UIContext<InputAction>& ctx, Entity& parent, int base,
                      const std::string& name, const std::string& key,
                      const std::vector<const api::SessionSummary*>& collected,
                      AppComponent& app, const std::string& q, float panelW,
                      bool archivedStyle = false, bool catchAll = false,
                      bool headerless = false, int cap = kBucketCap,
                      const model::ListSection* section = nullptr,
                      SectionPlacement placement = SectionPlacement::List);

    struct VisibleKey {
        std::string folder;
        std::size_t bucketsRev = 0;
        std::uint64_t subagentRev = 0;
        std::uint64_t expandedRev = 0;
        std::uint64_t orderRev = 0;
        int limit = -1;
        int members = -1;
        std::string query;
        std::uint64_t hysteresisRev = 0;
        // The order the members were sorted in, and the creation times that
        // order reads: either moving re-sorts the drawn list.
        std::string sortOrder;
        std::uint64_t createdAtRev = 0;
        bool operator==(const VisibleKey& o) const {
            return folder == o.folder && bucketsRev == o.bucketsRev &&
                   subagentRev == o.subagentRev && expandedRev == o.expandedRev &&
                   orderRev == o.orderRev && limit == o.limit &&
                   members == o.members && query == o.query &&
                   hysteresisRev == o.hysteresisRev &&
                   sortOrder == o.sortOrder && createdAtRev == o.createdAtRev;
        }
    };
    struct VisibleCache {
        VisibleKey key;
        std::vector<model::VisibleRow> rows;
    };
    std::unordered_map<std::string, VisibleCache> visibleByFolder_;
    // The folder being drawn right now; set by render_folder for render_group.
    const std::vector<model::VisibleRow>* visible_ = nullptr;

    // ---- collapsible group header (shared by folders + time-groups) ----
    // Renders the chevron + name + right-aligned count header for a group and
    // wires its click-to-collapse. Returns the resolved `collapsed` state so
    // the caller knows whether to emit body rows. `count` is shown in the
    // unified count column so folder heads + time-group heads land flush with
    // the smart-view counts.
    static theme::Color folder_count_color(const model::FolderState& f) {
        switch (f.read) {
            case model::CatalogRead::Failed: return theme::destructive();
            case model::CatalogRead::Loading: return theme::text_faint();
            case model::CatalogRead::Fresh: break;
        }
        return f.attention > 0 ? theme::accent() : theme::text_faint();
    }

    bool render_group_header(UIContext<InputAction>& ctx, Entity& parent,
                             int base, const std::string& name,
                             const std::string& key,
                             const model::FolderState& folderState,
                             theme::Color headColor, AppComponent& app,
                             const std::string& q, float panelW);

    // ---- render one collapsible group (header + its rows) ----
    // `members` is the pre-collected, already-filtered row list for this group.
    // Returns the group's member count (so the caller drives the no-results
    // state); a collapsed group still counts (its header stays visible).
    int render_group(UIContext<InputAction>& ctx, Entity& parent, int base,
                     const std::string& name, const std::string& key,
                     const std::vector<const api::SessionSummary*>& members,
                     AppComponent& app, const std::string& q, float panelW,
                     bool archived, bool headerless, int, int limit,
                     const RowWindow& win, const model::FolderState& folderState,
                     SectionPlacement placement = SectionPlacement::List);



    // ---- search notes, settings hits, suggestions ------------------------
    // The lines above the results: what was ignored, how much of the
    // history was actually read, and how many matched. A count without
    // its coverage is the failure the index exists to avoid.
    void render_search_notes(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app, float panelW);

    // Include settings: up to five live settings under the thread results,
    // each opening its pane with the row revealed. Gaps don't draw here --
    // the reader came for a switch.
    int render_settings_matches(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, float panelW);

    hanabi::search::SuggestionList current_suggestions(AppComponent& app) {
        hanabi::search::SuggestionContext ctx;
        ctx.sections = {"Pinned", "Needs you", "Recents", "Archived", "Personal"};
        for (const auto& sp : app.spaces)
            if (!sp.name.empty()) ctx.sections.push_back(sp.name);
        for (const auto& f : app.webFolders.folders) ctx.sections.push_back(f.name);
        return hanabi::search::suggestions(app.searchQuery, ctx);
    }

    // The field's keyboard, resolved where the drawn order is known.
    // Suggestions own the arrows while they are open; otherwise the id
    // cursor walks drawn results, clamped, entering at the nearest end.
    void drive_search_keyboard(UIContext<InputAction>& ctx, AppComponent& app);

    void render_search_suggestions(UIContext<InputAction>& ctx, Entity& uiRoot,
                                   AppComponent& app,
                                   const LayoutComponent::Rect& r);

    // Custom-view Home sections: placement section or both draws above the
    // thread list while work is shown and nobody is searching, eight rows
    // at a time with the view's own tally.
    void render_view_sections(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app, float panelW);

    // ---- search snippets -------------------------------------------------
    // The line a matching row matched ON. Preference order is "the sentence
    // the user would recognise": a transcript we are already holding in memory
    // beats the list's one-line preview. The DISK cache is not read here even
    // though the filter matches against it — that is a file read per row per
    // frame, and this runs inside the render loop; a row that matched on
    // cached content it cannot afford to re-read falls back to its preview
    // (see the REPORT).
    void snippet_for(const api::SessionSummary& s, AppComponent& app,
                     const std::string& q, std::string& out) {
        out.clear();
        snippet_.reset();
        if (q.empty() || buckets_.parsed_query().text.empty()) return;
        // The index quotes the line it matched on, tool lines included and
        // labelled as such. A title-only hit shows no snippet rather than
        // an unrelated preview with nothing lit in it.
        snippet_ = app.searchIndex.index.snippet(s.id, buckets_.parsed_query());
        if (snippet_) out = snippet_->text;
    }

    // The snippet line itself. NO padding: the highlight bands are placed from
    // the element's own rect plus the renderer's text margin (gap #51), so a
    // padded element would put the text somewhere the bands are not. The
    // indent is a margin, which moves the element and its text together.
    void render_snippet(UIContext<InputAction>& ctx, Entity& parent,
                        const std::string& text, const std::string&,
                        float panelW);

    // ---- high-signal chat row ----
    // `panelW` is the live sidebar width (LayoutComponent::sidebar.width).
    // Returns the row entity's id so the caller can read its laid-out rect and
    // its press state for drag-to-reorder.
    afterhours::EntityID render_chat_row(UIContext<InputAction>& ctx,
                                         Entity& parent, int id,
                                         const api::SessionSummary& s,
                                         AppComponent& app, bool archived,
                                         float panelW,
                                         const std::string& sectionKey = "",
                                         bool child = false);

    // The indent of a child row under its parent: the parent's glyph slot
    // plus the gap, so the child's own glyph lines up under the parent's
    // title.
    static constexpr float kChildIndent = kGlyphW + 6.0f;
    // The leading strip of a parent row that folds instead of opening.
    static constexpr float kFoldHitW = 28.0f;
};

}  // namespace ecs
