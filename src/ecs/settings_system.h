#pragma once
#include "../ui/screen_capture.h"

// Settings overlay (Phase K). Renders a centered settings sheet over a dimmed
// full-window backdrop when AppComponent::showSettings is true. Closes on
// Cmd+, (toggle), Esc, the ✕ close button, or clicking the backdrop.
// LAYOUT — a wide two-column sheet at normal desktop widths, collapsing to a
// single scrollable column before either column becomes cramped. Control widths
// derive from the current panel width, so both modes retain the same gutters.
// ─── PERSISTENCE + SYNC ─────────────────────────────────────────────────────
// Every WIRED control persists LOCALLY first: it writes through the Settings
// singleton, which auto-saves to the on-disk settings JSON immediately
// (mirrors set_theme). A change also flips Settings' sync-dirty flag; the
// loader (loader_system.h, drive_settings_sync) DEBOUNCES it and best-effort
// PUSHES a snapshot to the backend via ApiClient::update_settings so the web
// app matches local. With the zero-config mock the push stores in memory; a
// real backend only activates when the user sets settings_update_path in their
// LOCAL config (never committed). If no write path is configured, local-only
// persistence still works and no error is surfaced.
// The web PUT-preferences schema fields we map onto: defaultModelId, yapLevel,
// memoryBackend, notificationSound, autoArchiveDays (+ theme/font which stay
// CLIENT-LOCAL — the web schema has no theme/font field).
// WIRED (persist locally + sync):
//   Appearance · Theme  (Light/Dark/System)   — client-local (theme::set_mode).
//   Appearance · Rotate theme (Off/15m/30m/1h) — client-local; the interval
//     persists, the palette it lands on does not (theme_rotation_system.h).
//   Appearance · Font family + emphasis — client-local (FontManager/CoreText).
//   Custom colours · Accent + Find highlight (named swatches) — client-local;
//     layered over whichever palette is active (src/ui/theme.h).
//   Behavior · Yap level (No yapping/A little/Full).
//   Behavior · Auto-archive (Never/5/14/30 days).
//   Behavior · Memory backend (Traditional/Hindsight).
//   Notifications · Sound (Off/Ping).
//   Data · cache usage + clear / cache limit / export — client-local.
//   Account · identity + counts — read-only /whoami.
// Model and effort are selected from the composer's live picker, not duplicated
// here. Controls without a working action are omitted.
// "System" theme tracks the real macOS appearance via hanabi::os_is_dark_mode()
// (afterhours exposes no OS-appearance query — see afterhours_gaps.md #16).
// Owns this file only. The gear button that would toggle showSettings lives in
// sidebar_system.h (owned by another agent); Cmd+, opens/closes this overlay.

#include <array>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>
#include <vector>
#include <algorithm>
#include <cctype>
#include <regex>

#include <afterhours/src/plugins/files.h>

#include "../api/butterfly_client.h"
#include "../api/disk_cache.h"
#include "../core/surface_tabs.h"
#include "../settings.h"
#include "../text_zoom.h"
#include "../util/prof.h"
#include "../version.h"
#include "../native_extras.h"  // hanabi::os_is_dark_mode (System theme)
#include "../keys.h"
#include "../shortcuts.h"
#include "../global_hotkeys.h"
#include "../native_extras.h"
#include "../ui/font_system.h"
#include "global_hotkey_apply.h"
#include "theme_rotation_system.h"  // theme_rotation::restart (interval clock)
#include "scroll_keep.h"
#include "sidebar_buckets.h"
#include "ui_imports.h"
#include "settings_pane_list.h"
#include "../menubar.h"  // the shortcut recorder's C seam

#include "../ui/icons.h"
#include "keycap_row.h"
#include "../ui/inbox_triage.h"
#include "../menu_catalog.h"
#include "../ui/secondary_surface.h"
#include "../ui/background.h"
#include "../ui/settings_catalog.h"
#include "../ui/experiments.h"
#include "../api/web_experiments.h"
#include "../build_stamp.h"
#include "bug_report_open.h"
#include "../ui/link_detect.h"
#include "../util/clipboard.h"
#include "../ui/settings_transfer.h"
#include "../line_spacing.h"
#include "../ui/minimap_marks.h"
#include "../core/model_menu.h"
#include "../ui/effort_menu.h"
#include "../ui/slash_commands.h"
#include "../util/scroll_prefs.h"
#include "../ui/accessibility.h"
#include "../ui/control_state.h"
#include "../ui/edged_field.h"
#include "keyboard_focus.h"
#include "view_editor_open.h"

namespace ecs {

namespace cat = hanabi::settings_catalog;

// Large methods are defined in settings_unit.cpp and
// settings_rows_unit.cpp; the small row helpers stayed here, where the
// optimizer can still see through them.
struct SettingsSystem : afterhours::System<UIContext<InputAction>> {
    float dt_ = 0.016f;
    void for_each_with(Entity&, UIContext<InputAction>& ctx, float dt) override;

    // ---- layout constants (single source of truth for panel WIDTH + height +
    // the consistent vertical rhythm; Task B). A section = a small gap, a
    // header label, then its control. Between-section gap == kSectionGap;
    // label-> control gap is baked into the label's own bottom via kLabelH.
    // PANEL WIDTH is ONE constant (kPanelW). Every content-width computation
    // (segmented-control gutters etc.) derives from content_w() so they can't
    // drift. Widened from 360 → 600 so the whole section set fits WITHOUT
    // vertical scrolling on a normal window (Task 1).
    static constexpr float kPanelW = 820.0f;
    static constexpr float kNavRailW = 42.0f;
    static constexpr float kNavRowH = 27.0f;
    static constexpr float kNavGroupH = 16.0f;
    static constexpr float kNavGutter = 12.0f;
    static constexpr float kSearchRowH = 45.0f;
    static constexpr float kBodyH = 560.0f;
    static constexpr float kResultRowH = 38.0f;

    // The grouped form's metrics in one place. macOS owns the reference's
    // section insets, card radius, row height, separators and control
    // sizes, so these are measured off its captures (20pt pane inset,
    // 10pt card padding, 44pt rows, 56pt card-to-card, 38x24 switch)
    // with the source-stated numbers kept exact where source has them
    // (16pt heading, 14pt origin column, legend spacing). Type doesn't
    // shrink at 90% window zoom: chrome clamps to 100-150% before it
    // picks an interface step, and Hanabi scopes text_scale to the
    // transcript alone, so Settings at 0.9 is Settings at 1.0.
    struct FormMetrics {
        static constexpr float paneInset = 20.0f;
        static constexpr float formMaxW = 704.0f;
        static constexpr float cardPad = 10.0f;
        static constexpr float cardRadius = 10.0f;
        static constexpr float rowH = 44.0f;
        static constexpr float helpLineH = 15.0f;
        static constexpr float sectionTop = 30.0f;
        static constexpr float sectionTitleH = 18.0f;
        static constexpr float sectionBottom = 8.0f;
        static constexpr float controlGap = 16.0f;
    };
    static float form_body_px() { return 13.0f * theme::type::point_scale(); }
    static float form_section_px() { return 13.0f * theme::type::point_scale(); }
    // A section heading's type, in one place. The sheets leave grouped-Form
    // type to the lane, and this lane's choice is 13 semibold; three paths
    // drew it separately and two of them had drifted to bold, so Keyboard's
    // cards and Appearance's didn't wear the same heading.
    static ComponentConfig& section_heading(ComponentConfig& cfg) {
        cfg.with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(form_section_px())
            .with_font_weight(afterhours::colors::FontWeight::SemiBold)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f);
        return cfg;
    }
    static theme::Color card_color() {
        return theme::over_opacity(theme::text_primary(), theme::panel_bg(), 0.055);
    }
    static float nav_width() {
        float widest = 0.0f;
        for (const cat::PaneInfo& m : cat::kPanes)
            if (m.listed)
                widest = std::max(widest, theme::text_px(m.label, theme::type::MD,
                                                         theme::type::EMPHASIS));
        return std::clamp(std::ceil(widest) + 56.0f, 210.0f, 270.0f);
    }
    // Below this the sheet cannot sit beside the host and still be read.
    static constexpr float kMinSheetW = kSettingsMinSheetW;
    static constexpr float kPaneFoot = 12.0f;
    static constexpr float kPadH = hanabi::surface::kSheetPadH;
    // Usable content width inside the panel (both horizontal pads removed).
    // Usable content width for controls in the CURRENTLY-rendering column.
    // Two-column layout: set per-column to col_w() before rendering that
    // column's rows so every segmented control sizes to its column, not the
    // whole panel. Defaults to the full content width (single-column fallback).
    // ONE source of truth — no hardcoded widths drift.
    float content_w() const {
        return active_col_w_ > 0.0f ? active_col_w_ : full_content_w();
    }
    // Full inside-panel width: both horizontal pads, and the scrollbar the
    // sheet grows when its content outruns the window. Without that reserve
    // the right column's last segment sits under the bar -- which is exactly
    // how "Amber", "Shown" and "Export all" came to be shaved.
    static constexpr float kScrollbarW = 14.0f;
    static constexpr float kColGap = 24.0f;
    float full_content_w() const {
        return active_panel_w_ - kPadH * 2.0f - kScrollbarW;
    }
    // Column geometry: two equal columns split from this frame's panel width.
    float col_w() const {
        return (full_content_w() - kColGap) * 0.5f;
    }
    static constexpr float kPadV = hanabi::surface::kSheetPadV;
    static constexpr float kHeaderH = hanabi::surface::kHeaderH;
    static constexpr float kTitleH = hanabi::surface::kTitleH;
    static constexpr float kSubtitleH = hanabi::surface::kSubtitleH;
    // Group headers (Appearance / Behavior / …). ONE per group; controls stack
    // under it, each with its own compact inline name (kRowNameH). Grouping
    // keeps the whole set inside a normal window without scrolling (Task 1).
    static constexpr float kGroupGap = 14.0f;    // space above a group label
    static constexpr float kLabelH = 18.0f;      // group header label height
    static constexpr float kLabelPadB = 3.0f;    // gap under a group label
    static constexpr float kGroupH = kGroupGap + kLabelH + kLabelPadB;
    static constexpr float kRowNameH = 15.0f;
    static constexpr float kControlToNameGap = 7.0f;
    static constexpr float kRowNameGap = 3.0f;
    static constexpr float kRowNameFoot =
        kControlToNameGap + kRowNameH + kRowNameGap;
    static constexpr float kThemeRowH = 36.0f;   // a stacked control line
    // A segment button is exactly its row, and this constant is why there is
    // one number rather than two. Five builders (theme_choice, rotate_choice,
    // font_choice_btn, real_segmented, swatch_btn) each wrote `pixels(32)`
    // into a `pixels(kThemeRowH)` row, so forty-four buttons drew 1px above
    // and 1px below the box their row set aside for them -- the whole of
    // "many buttons are going outside the bounds", one rule spelled twice.
    // 30 and not 32 because kThemeRowH is what the SHEET is measured from
    // (kRowNameFoot + kThemeRowH is a group's height); growing the button
    // would have moved every section under it.
    static constexpr float kSegBtnH = kThemeRowH;
    static constexpr float kCacheRowH = 36.0f;   // usage + clear button
    // The export row is two lines, not one: the destination is a PATH now
    // that the user can choose it, and a path plus two buttons does not fit
    // across one 264px column without truncating the path to uselessness.
    static constexpr float kExportRowH = 64.0f;  // destination line + buttons
    static constexpr float kLimitRowH = 30.0f;   // cache-limit segmented control
    static constexpr float kAccountRowH = 24.0f;
    static constexpr float kSoonRowH = 28.0f;
    static constexpr float kFootnoteGap = 14.0f;
    static constexpr float kFootnoteH = 18.0f;   // footnote line

  public:
    void render_header(UIContext<InputAction>& ctx, Entity& parent,
                       AppComponent& app) {
        // Hosted in a TAB, the pane has no title block and no close of its
        // own: the chip in the strip already says "Settings" and its x is
        // the close, so a second title and a second x are two copies of
        // what the tab is. The reference's Settings tab starts straight
        // into its content (captured at bffecaf6). The sheet path keeps
        // both, because a sheet has neither.
        if (app.settingsHostW > 0.0f) return;
        auto header = div(ctx, mk(parent, 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kHeaderH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(10), .right = pixels(16),
                                      .left = pixels(20)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_header"));
        auto titleRow = div(ctx, mk(header.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{
                    percent(1.0f),
                    pixels(std::max(kTitleH,
                                    hanabi::control::kComfortableHitTarget))})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_title_row"));
        div(ctx, mk(titleRow.ent(), 1),
            ComponentConfig{}
                .with_label("Settings")
                .with_size(ComponentSize{pixels(full_content_w() - 34.0f),
                                         pixels(kTitleH)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::H1)
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("settings_title"));
        auto closeBtn = button(ctx, mk(titleRow.ent(), 2),
            ComponentConfig{}

                .with_size(ComponentSize{
                    pixels(hanabi::control::kComfortableHitTarget),
                    pixels(hanabi::control::kComfortableHitTarget)})
                .with_margin(Margin{.left = pixels(8)})
                .with_custom_background(theme::panel_bg())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_on_draw_fg(hanabi::icons::draw_fg(
                    "close", "\xc3\x97", theme::text_secondary(), 14.0f))
                .with_debug_name("settings_close"));
        if (closeBtn) app.requestCloseActiveTab = true;
    }

    static RectangleType layout_sidebar_rect() {
        auto* layout = find_singleton<LayoutComponent>();
        if (layout == nullptr || layout->sidebarCollapsed)
            return RectangleType{0.0f, 0.0f, 0.0f, 0.0f};
        const auto& r = layout->sidebar;
        return RectangleType{r.x, r.y, r.width, r.height};
    }

    void adopt_open_state(UIContext<InputAction>& ctx, AppComponent& app) {
        app.settingsReturnFocus = static_cast<int>(ctx.focus_id);
        invalidate_disk_usage();
        if (!app.settingsRoute.empty()) {
            const std::string slug = app.settingsRoute;
            app.settingsRoute.clear();
            if (cat::is_known_slug(slug))
                app.settingsPane = cat::pane_info(cat::pane_from_slug(slug)).slug;
            else if (app.settingsPane.empty())
                app.settingsPane =
                    cat::pane_info(cat::pane_from_slug(
                                       Settings::get().get_settings_pane()))
                        .slug;
        } else if (app.settingsPane.empty() ||
                   !cat::is_known_slug(app.settingsPane)) {
            app.settingsPane =
                cat::pane_info(
                    cat::pane_from_slug(Settings::get().get_settings_pane()))
                    .slug;
        }
        app.settingsQuery.clear();
        app.settingsRevealRow.clear();
        app.settingsRevealFrames = 0;
        app.settingsFocusZone = static_cast<int>(cat::Zone::Search);
        app.settingsFocusIndex = 0;
        searchFocusFrames_ = 3;
    }

    void release_focus(UIContext<InputAction>& ctx, AppComponent& app) {
        if (app.settingsReturnFocus != 0) {
            const afterhours::EntityID id = restored_focus_id(app);
            if (id != 0) {
                ctx.set_focus(id);
                restoreId_ = id;
                restoreFrames_ = 3;
            }
            app.settingsReturnFocus = 0;
        }
        app.settingsQuery.clear();
        app.settingsRevealRow.clear();
        app.settingsRevealFrames = 0;
        searchFocusFrames_ = 0;
    }

    // The id captured on open, unless the widget that owned it is gone -- the
    // sidebar rebuilds its whole column while it hosts the pane list, so the
    // opener is a NEW entity by the time the sheet closes. Falling back to the
    // gear by name puts the keyboard where the reader left it rather than on
    // whatever the framework grabs first.
    static afterhours::EntityID restored_focus_id(const AppComponent& app) {
        const auto captured =
            static_cast<afterhours::EntityID>(app.settingsReturnFocus);
        auto opt = afterhours::ui::UICollectionHolder::getEntityForID(captured);
        if (opt.valid() && opt->has<afterhours::ui::UIComponent>() &&
            opt->get<afterhours::ui::UIComponent>().was_rendered_to_screen)
            return captured;
        for (const auto& handle :
             afterhours::ui::UICollectionHolder::get().collection
                 .get_entities()) {
            if (!handle) continue;
            Entity& e = *handle;
            if (!e.has<afterhours::ui::UIComponentDebug>()) continue;
            if (e.get<afterhours::ui::UIComponentDebug>().name() ==
                "sb_settings")
                return e.id;
        }
        return captured;
    }

    void clear_query(AppComponent& app) {
        app.settingsQuery.clear();
        app.settingsFocusZone = static_cast<int>(cat::Zone::Search);
        app.settingsFocusIndex = 0;
        searchFocusFrames_ = 2;
    }

    void follow_route(AppComponent& app) {
        const std::string slug = app.settingsRoute;
        app.settingsRoute.clear();
        if (!cat::is_known_slug(slug)) return;
        select_pane(app, cat::pane_from_slug(slug));
        app.settingsQuery.clear();
    }

    static cat::Pane current_pane(const AppComponent& app) {
        return cat::pane_from_slug(app.settingsPane);
    }

    static bool row_is_extra(std::string_view id) {
        return id == "global_chords" || id == "command_chords" || id == "inbox_triage" ||
               id == "store_catalog" || id == "store_installed" || id == "store_urls";
    }

    static bool row_available(std::string_view id) {
        if (row_is_extra(id)) return false;
        if (id == "font_weight") return available_font_weight_count() > 1;
        // A machine with only the bundled code face has no code choice to
        // offer, though its size still means something.
        if (id == "code_font") return hanabi::fonts::code_families().size() > 1;
        return true;
    }

    void select_pane(AppComponent& app, cat::Pane pane) {
        const char* slug = cat::pane_info(pane).slug;
        if (app.settingsPane == slug) return;
        if (pane == cat::Pane::Storage) invalidate_disk_usage();
        app.settingsPane = slug;
        Settings::get().set_settings_pane(app.settingsPane);
        app.settingsFocusZone = static_cast<int>(cat::Zone::Nav);
        app.settingsFocusIndex = cat::pane_index(pane);
    }

    static cat::Focus read_focus(const AppComponent& app,
                                 const cat::Stops& stops) {
        cat::Focus f;
        f.zone = static_cast<cat::Zone>(app.settingsFocusZone);
        f.index = app.settingsFocusIndex;
        return cat::clamp_focus(f, stops);
    }

    static void write_focus(AppComponent& app, const cat::Focus& f) {
        app.settingsFocusZone = static_cast<int>(f.zone);
        app.settingsFocusIndex = f.index;
    }

    void apply_keyboard(UIContext<InputAction>& ctx, AppComponent& app,
                        const cat::Stops& stops,
                        const std::vector<cat::Hit>& hits,
                        const std::vector<const cat::Row*>& paneRows);

    void select_pane_from_nav(AppComponent& app, int index) {
        select_pane(app, cat::pane_at(index));
        app.settingsFocusZone = static_cast<int>(cat::Zone::Nav);
        app.settingsFocusIndex = index;
    }

    void reveal(AppComponent& app, const cat::Hit& hit) {
        select_pane(app, hit.pane());
        app.settingsQuery.clear();
        app.settingsRevealRow = hit.id();
        app.settingsRevealFrames = kRevealFrames;
        if (hit.row == nullptr) return;  // a gap has no control to focus
        const std::vector<const cat::Row*> rows = visible_rows(hit.pane());
        for (size_t i = 0; i < rows.size(); ++i)
            if (std::string_view(rows[i]->id) == hit.id()) {
                app.settingsFocusZone = static_cast<int>(cat::Zone::Content);
                app.settingsFocusIndex = static_cast<int>(i);
            }
    }

    static std::vector<const cat::Row*> visible_rows(cat::Pane pane) {
        std::vector<const cat::Row*> out;
        for (const cat::Row* r : cat::rows_in(pane))
            if (row_available(r->id)) out.push_back(r);
        return out;
    }

    void render_search_field(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app, float width) {
        auto row = div(ctx, mk(parent, 400),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(width), pixels(kSearchRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(10), .right = pixels(8),
                                      .left = pixels(8)})
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name("settings_search_row"));
        auto chrome = hanabi::surface::field(std::max(60.0f, width - 16.0f), 11, 27.0f);
        chrome.with_corner_radius(6.0f);
        auto input = hanabi::ui::edged_text_input(
            ctx, mk(row.ent(), 2), app.settingsQuery, chrome,
            "settings_search", theme::type::MD, "Search settings");
        hanabi::a11y::set_name(input.ent(), "Search settings");
        searchFieldId_ = focusable_field(input.ent());
        const bool pressedInField = ctx.mouse.just_pressed &&
            input.ent().has<afterhours::ui::UIComponent>() &&
            afterhours::ui::is_mouse_inside(ctx.mouse.pos,
                input.ent().get<afterhours::ui::UIComponent>().rect());
        if (pressedInField &&
            app.settingsFocusZone != static_cast<int>(cat::Zone::Search)) {
            app.settingsFocusZone = static_cast<int>(cat::Zone::Search);
            app.settingsFocusIndex = 0; searchFocusFrames_ = 2;
        }
    }

    void render_nav(UIContext<InputAction>& ctx, Entity& parent,
                    AppComponent& app, cat::Pane selected, float navW,
                    float bodyH, bool rail, const cat::Focus& focus,
                    bool hosted = false);

    // Scroll `colEnt` so `rowId` is inside its `viewH`, using last frame's
    // layout; only when the row to reveal changed since the last call.
    static void reveal_in(Entity& colEnt, afterhours::EntityID rowId, float viewH) {
        static afterhours::EntityID revealed = -1;
        static int settle = 0;
        if (rowId != revealed) {
            revealed = rowId;
            settle = 3;  // a few frames: the first ones may not be laid out yet
        }
        if (settle <= 0 || !colEnt.has<afterhours::ui::HasScrollView>() ||
            !colEnt.has<afterhours::ui::UIComponent>())
            return;
        --settle;
        auto row = afterhours::EntityHelper::getEntityForID(rowId);
        if (!row.valid() || !row->has<afterhours::ui::UIComponent>()) return;
        const auto colRect = colEnt.get<afterhours::ui::UIComponent>().rect();
        const auto rowRect = row->get<afterhours::ui::UIComponent>().rect();
        auto& sv = colEnt.get<afterhours::ui::HasScrollView>();
        // rect() is the row's layout position; the scroll is applied at draw.
        const float top = rowRect.y - colRect.y - sv.scroll_offset.y;
        const float bottom = top + rowRect.height;
        float target = sv.scroll_offset.y;
        if (bottom > viewH) target += bottom - viewH + 4.0f;
        else if (top < 0.0f) target += top - 4.0f;
        else return;
        sv.scroll_offset.y = target;
        hanabi::set_scroll_target_y(sv, target);
        sv.clamp_scroll();
    }

    void render_results(UIContext<InputAction>& ctx, Entity& parent,
                        AppComponent& app, const std::vector<cat::Hit>& hits,
                        float navW, float bodyH, const cat::Focus& focus);

    void render_pane_column(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, cat::Pane pane,
                            const std::vector<const cat::Row*>& rows,
                            float colW, float bodyH, const cat::Focus& focus,
                            bool searching);

    hanabi::ui::ScrollMemory paneScroll_;

    void scroll_reveal_into_view(Entity& scrollEnt, float viewH) {
        if (focusAnchor_ == 0) return;
        if (!scrollEnt.has<afterhours::ui::HasScrollView>()) return;
        auto opt = afterhours::ui::UICollectionHolder::getEntityForID(
            focusAnchor_);
        if (!opt.valid() || !opt->has<afterhours::ui::UIComponent>()) return;
        if (!scrollEnt.has<afterhours::ui::UIComponent>()) return;
        auto& sv = scrollEnt.get<afterhours::ui::HasScrollView>();
        const float rowY = opt->get<afterhours::ui::UIComponent>().rect().y;
        const float viewY =
            scrollEnt.get<afterhours::ui::UIComponent>().rect().y;
        const float rowH = opt->get<afterhours::ui::UIComponent>().rect().height;
        const float want = cat::reveal_offset(rowY, viewY, rowH, viewH, 0.0f);
        sv.scroll_offset.y = want;
        hanabi::set_scroll_target_y(sv, want);
        sv.clamp_scroll();
    }

    // An origin mark: a 10 glyph in a 14 column. Drawn rather than taken
    // from the atlas, because the atlas has no laptop, person or server
    // arrow and a stand-in sprite would say the wrong thing at this size.
    static theme::Color origin_ink(cat::Origin o) {
        switch (o) {
            case cat::Origin::Device: return theme::over_opacity(theme::text_secondary(), card_color(), 0.65);
            case cat::Origin::Account: return theme::status_active();
            case cat::Origin::Sent: return theme::accent();
            case cat::Origin::FromServer: return theme::accent();
        }
        return theme::text_secondary();
    }

    static void draw_origin_mark(RectangleType rc, cat::Origin o) {
        const theme::Color c = origin_ink(o);
        const float cx = rc.x + rc.width * 0.5f;
        const float cy = rc.y + rc.height * 0.5f;
        const float u = hanabi::viewport::px(1.0f);
        const float t = 1.2f * u;
        const auto line = [&](float x0, float y0, float x1, float y1) {
            afterhours::draw_line_ex(afterhours::vec2{cx + x0 * u, cy + y0 * u},
                                     afterhours::vec2{cx + x1 * u, cy + y1 * u}, t, c);
        };
        if (o == cat::Origin::Device) {
            // A laptop: screen, then its base.
            line(-4, -4, 4, -4); line(4, -4, 4, 2);
            line(4, 2, -4, 2); line(-4, 2, -4, -4);
            line(-5.5f, 4, 5.5f, 4);
        } else if (o == cat::Origin::Account) {
            // A person: head over shoulders.
            afterhours::draw_circle(static_cast<int>(cx),
                                    static_cast<int>(cy - 2.5f * u), 2.0f * u, c);
            line(-4, 4.5f, -4, 3); line(-4, 3, 0, 1.5f);
            line(0, 1.5f, 4, 3); line(4, 3, 4, 4.5f);
        } else {
            // The server, with the arrow saying which way the choice travels.
            line(-5, -4.5f, 1, -4.5f); line(1, -4.5f, 1, 4.5f);
            line(1, 4.5f, -5, 4.5f); line(-5, 4.5f, -5, -4.5f);
            line(-5, 0, 1, 0);
            const float dir = o == cat::Origin::Sent ? -1.0f : 1.0f;
            line(4.5f, -dir * 4, 4.5f, dir * 4);
            line(4.5f, dir * 4, 2.5f, dir * 1.5f);
            line(4.5f, dir * 4, 6.5f, dir * 1.5f);
        }
    }

    // The first section of a pane names only the marks that pane draws:
    // 12 between origins, 4 between a 10 glyph and its 10 muted label, in
    // a card of its own. Derived from the registry, so a pane that gains a
    // server row gains its legend entry in the same commit.
    void render_origin_legend(UIContext<InputAction>& ctx, Entity& parent,
                              cat::Pane pane, float inner);

    // What this pane does not have, outside the cards. A disabled row in a
    // grouped form reads as "you disabled this", so the admission gets its
    // own note: a small heading, then a name, a sentence and a status pill
    // for each gap. Nothing here takes a press.
    void render_gap_note(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app, cat::Pane pane, float inner);

    void render_row(UIContext<InputAction>& ctx, Entity& parent,
                    AppComponent& app, const cat::Row& row, bool focused,
                    bool activate);

    // A section card for blocks the catalog doesn't draw row by row
    // (Keyboard's chord lists). Same geometry as the catalog cards.
    Entity& form_card(UIContext<InputAction>& ctx, Entity& parent, int id,
                      const std::string& title) {
        const float inner = content_w() + FormMetrics::cardPad * 2.0f;
        if (!title.empty()) {
            auto heading = div(ctx, mk(parent, id),
                section_heading(ComponentConfig{}
                    .with_label(title)
                    .with_size(ComponentSize{pixels(inner), pixels(FormMetrics::sectionTitleH)})
                    .with_margin(Margin{.top = pixels(FormMetrics::sectionTop),
                                        .bottom = pixels(FormMetrics::sectionBottom),
                                        .left = pixels(FormMetrics::cardPad)})
                    .with_debug_name("settings_section_" + slug(title))));
            hanabi::a11y::set_name(heading.ent(), title, hanabi::a11y::Role::Heading);
        }
        auto card = div(ctx, mk(parent, id + 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(inner), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.right = pixels(FormMetrics::cardPad),
                                      .left = pixels(FormMetrics::cardPad)})
                .with_margin(Margin{.top = pixels(title.empty() ? 24.0f : 0.0f)})
                .with_custom_background(card_color())
                .with_corner_radius(FormMetrics::cardRadius)
                .with_debug_name("settings_card_" + slug(title)));
        formRuled_ = false;
        return card.ent();
    }

    void form_rule(UIContext<InputAction>& ctx, Entity& parent, int id) {
        if (!formRuled_) { formRuled_ = true; return; }
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(1)})
                .with_custom_background(theme::over_opacity(theme::text_secondary(), card_color(), 0.10))
                .with_roundness(0.0f)
                .with_debug_name("settings_form_rule_" + std::to_string(id)));
    }

    // The 38x24 switch as a standalone button, for rows that carry a
    // recorder beside it.
    bool switch_button(UIContext<InputAction>& ctx, Entity& parent, int id,
                       bool on, const std::string& dbg, const std::string& name) {
        const theme::Color trackC = on ? theme::Color{52,120,246,255} : theme::switch_off_track();
        auto btn = button(ctx, mk(parent, id),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(38), pixels(24)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::Color{0,0,0,0})
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_on_draw_fg([on, trackC](RectangleType rc) {
                    const float u = hanabi::viewport::px(1.0f);
                    afterhours::draw_rectangle_rounded(rc, 1.0f, 12, trackC);
                    const float d = 20.0f * u;
                    const float x = on ? rc.x + rc.width - d - 2*u : rc.x + 2*u;
                    afterhours::draw_circle(static_cast<int>(x + d*0.5f),
                        static_cast<int>(rc.y + rc.height*0.5f), d*0.5f,
                        theme::Color{255,255,255,255});
                })
                .with_roundness(0.0f)
                .with_debug_name(dbg));
        hanabi::a11y::set_name(btn.ent(), name + (on ? ", on" : ", off"),
                               hanabi::a11y::Role::Checkbox);
        return static_cast<bool>(btn);
    }

    // A chord row's label column: what the recorder and switch leave.
    float chord_label_w(float recorderW) const {
        return std::max(50.0f, content_w() - recorderW - 38.0f - 24.0f);
    }

    void render_global_rows(UIContext<InputAction>& ctx, Entity& outer,
                            AppComponent& app);

    // Screenshot to composer (Issues iss-xxxx): the fixed chord and its switch.
    // Its own row rather than a third recorder: it is the one chord held while
    // the app is in the background, so it is off until asked for, and says so.
    void render_capture_hotkey_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app, int& id);

    void capture_global(AppComponent& app) {
        const auto slot = static_cast<hanabi::globals::Slot>(
            app.globalRecording);
        std::optional<hanabi::shortcuts::Shortcut> candidate;
        int key = 0;
        unsigned char modifiers = 0;
        if (menubar_take_recorded_shortcut(&key, &modifiers))
            candidate = hanabi::shortcuts::Shortcut{key, modifiers};
        else
            candidate = hanabi::keys::capture_shortcut();
        if (!candidate.has_value()) return;

        const auto other = slot == hanabi::globals::Slot::NewTask
                               ? hanabi::globals::Slot::Palette
                               : hanabi::globals::Slot::NewTask;
        const auto check = hanabi::globals::validate(
            slot, *candidate, Settings::get().get_global_shortcut(other));
        if (!check.ok) {
            app.globalMessage = check.explanation;
            return;
        }
        const auto previous = Settings::get().get_global_shortcut(slot);
        Settings::get().set_global_shortcut(slot, *candidate);
        app.globalRecording = -1;
        if (!apply_globals(app)) {
            Settings::get().set_global_shortcut(slot, previous);
            apply_globals(app);
            app.globalRecording = static_cast<int>(slot);
            app.globalMessage =
                "Another app already owns that chord. Kept " +
                hanabi::shortcuts::display(previous) + ".";
            return;
        }
        app.globalMessage.clear();
    }

    static bool apply_globals(AppComponent&) {
        return apply_global_hotkeys_from_settings();
    }

    void apply_globals_or_revert(AppComponent& app,
                                 hanabi::globals::Slot slot) {
        if (apply_globals(app)) {
            app.globalMessage.clear();
            return;
        }
        Settings::get().set_global_enabled(
            slot, !Settings::get().get_global_enabled(slot));
        apply_globals(app);
        app.globalMessage =
            "Another app already owns that chord, so it stays as it was.";
    }

    // The recorder, shared by the pane and nothing else. It lived only in
    // the cheat sheet before, which meant every recorder on this pane armed
    // itself and then listened to nobody.
    void capture_shortcut_recording(AppComponent& app) {
        if (app.escape == EscapeIntent::CancelShortcutRecording) {
            app.shortcutRecording = -1;
            app.triageRecording = -1;
            app.triageRecordingFirst.clear();
            app.globalRecording = -1;
            menubar_set_shortcut_recording(-1);
            return;
        }
        if (app.shortcutRecording < 0) return;
        std::optional<hanabi::shortcuts::Shortcut> candidate;
        int key = 0;
        unsigned char modifiers = 0;
        if (menubar_take_recorded_shortcut(&key, &modifiers))
            candidate = hanabi::shortcuts::Shortcut{key, modifiers};
        else
            candidate = hanabi::keys::capture_shortcut();
        if (!candidate) return;
        const auto command =
            static_cast<hanabi::shortcuts::Command>(app.shortcutRecording);
        const auto result = Settings::get().set_shortcut(command, *candidate);
        if (!result.ok) {
            app.shortcutMessage = result.explanation;
            return;
        }
        app.shortcutMessage.clear();
        app.shortcutRecording = -1;
        menubar_set_shortcut_recording(-1);
    }


    // The reader's contextual rules, as loaded: each rule that
    // survived, then one line for each that didn't. Editing lives in
    // settings.json (docs/KEYBINDINGS.md); this is where the app says
    // what it made of the file, so a dropped rule is visible somewhere
    // steadier than a toast.
    void render_keybinding_rules(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app) {
        (void)app;
        const auto& rules = Settings::get().keybinding_rules();
        const auto& warnings = Settings::get().keybinding_warnings();
        Entity& card = form_card(ctx, parent, 960, "Keybinding rules");
        // Always here, rules or not: it's the one chord with no menu
        // row, and the only pointer to the rules file in the app.
        help_line(ctx, card, 959,
                  "Shift F10 opens the menu for the row the keyboard is on. "
                  "Rules in settings.json can give a chord a different "
                  "command by focus; docs/KEYBINDINGS.md has the format.",
                  "settings_keybinding_intro");
        int id = 961;
        const auto& commands = hanabi::keybindings::all_commands();
        for (const auto& rule : rules) {
            const auto* command =
                hanabi::keybindings::find_command(commands, rule.command);
            std::string line = hanabi::shortcuts::display(rule.chord) + "  \xc2\xb7  " +
                               (command != nullptr ? command->title : rule.command);
            if (!rule.when.source.empty()) line += "  when " + rule.when.source;
            const int at = id++;
            help_line(ctx, card, at, line,
                      "settings_keybinding_rule_" + std::to_string(at));
        }
        for (const auto& warning : warnings) {
            const int at = id++;
            help_line(ctx, card, at, warning,
                      "settings_keybinding_warning_" + std::to_string(at));
        }
    }

    void render_shortcut_rows(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app);

    // Triage, per command. A recorder takes one key, then waits a second
    // for a second one: two keys make a sequence, one key and a pause make a
    // plain binding, and Escape cancels either way.
    void capture_triage_recording(AppComponent& app, float dt);

    void render_triage_rows(UIContext<InputAction>& ctx, Entity& outer,
                            AppComponent& app, float dt);

    void render_shortcut_reset(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app);

    void render_store_pane(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app);

    void render_pane_extras(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, cat::Pane pane) {
        if (pane == cat::Pane::Store) {
            render_store_pane(ctx, parent, app);
            return;
        }
        if (pane == cat::Pane::Shortcuts) {
            render_keybinding_rules(ctx, parent, app);
            render_global_rows(ctx, parent, app);
            render_shortcut_rows(ctx, parent, app);
            render_triage_rows(ctx, parent, app, dt_);
            Entity& foot = form_card(ctx, parent, 970, "");
            render_shortcut_editor_row(ctx, foot, app);
            form_rule(ctx, foot, 975);
            render_shortcut_reset(ctx, foot, app);
            div(ctx, mk(parent, 940),
                ComponentConfig{}
                    .with_label("Standard Mac shortcuts aren't here.")
                    .with_size(ComponentSize{pixels(content_w()), pixels(20)})
                    .with_margin(Margin{.top = pixels(12), .left = pixels(10)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("settings_shortcuts_note"));
            return;
        }
    }

    // Group header: a slightly-prominent label with a fixed gap above it
    // (kGroupGap) and a small gap to its first control below (kLabelPadB). ONE
    // per group (Appearance / Behavior / …); the group's controls stack under
    // it, each with its own compact inline row_name(). Uses MARGIN (not
    // padding) for the gaps: the autolayout stacks children by computed size +
    // margin, so margin adds real space BETWEEN elements.
    void group_label(UIContext<InputAction>& ctx, Entity& parent, int id,
                     const std::string& text, const std::string& dbg) {
        div(ctx, mk(parent, id),
            section_heading(ComponentConfig{}
                .with_label(text)
                .with_size(ComponentSize{percent(1.0f), pixels(kLabelH)})
                .with_margin(Margin{.top = pixels(kGroupGap),
                                    .bottom = pixels(kLabelPadB)})
                // Vertically center the label in its box so ascenders don't clip
                // against the box/scroll top edge (esp. the first group).
                .with_align_items(AlignItems::Center)
                .with_debug_name(dbg)));
    }

    static std::vector<std::string> wrap_form_text(const std::string& text,
                                                   float px, float w) {
        std::vector<std::string> lines; std::string cur, word;
        const auto push_word = [&](std::string piece) {
            // Words never split; a long one takes its line.
            std::string trial = cur.empty() ? piece : cur + " " + piece;
            if (!cur.empty() && theme::text_px(trial.c_str(), px) > w) {
                lines.push_back(cur); cur = piece;
            } else cur = trial;
        };
        for (char c : text) {
            if (c == ' ' || c == '\n') {
                if (!word.empty()) push_word(word);
                word.clear();
                if (c == '\n' && !cur.empty()) { lines.push_back(cur); cur.clear(); }
            } else word.push_back(c);
        }
        if (!word.empty()) push_word(word);
        if (!cur.empty()) lines.push_back(cur);
        return lines;
    }

    // Help as its own form row: a separator, then 12pt muted at a
    // 15pt line. Wrapping leaves 12pt because measured text clips
    // its last glyph in an exact box.
    void help_line(UIContext<InputAction>& ctx, Entity& parent, int id,
                   const std::string& text, const std::string& dbg) {
        muted_lines(ctx, parent, id, text, dbg, theme::type::MD,
                    FormMetrics::helpLineH, 36.0f, 20.0f, true);
    }

    // A gap row's detail, outside the form: 10 muted on the face's own
    // caption line, with no rule of its own. It used to go through the help
    // row at 12, which made the explanation bigger than the 10pt name it
    // belonged to and ruled it off from that name besides.
    void gap_line(UIContext<InputAction>& ctx, Entity& parent, int id,
                  const std::string& text, const std::string& dbg) {
        muted_lines(ctx, parent, id, text, dbg, theme::type::XS, 13.0f, 0.0f,
                    2.0f, false);
    }

    void muted_lines(UIContext<InputAction>& ctx, Entity& parent, int id,
                     const std::string& text, const std::string& dbg, float px,
                     float line_h, float floor_h, float padding, bool separator) {
        if (text.empty()) return;
        const float w = content_w();
        const auto lines = wrap_form_text(text, px, w - 12.0f);
        const bool ruled = separator && formRuled_;
        if (separator) formRuled_ = true;
        const float h = std::max(floor_h, line_h * static_cast<float>(lines.size()) + padding);
        auto block = div(ctx, mk(parent, id), ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(h + (ruled ? 1.0f : 0.0f))})
                .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg().with_roundness(0.0f).with_debug_name(dbg));
        int k = 0;
        if (ruled) div(ctx, mk(block.ent(), 900), ComponentConfig{}
                    .with_size(ComponentSize{pixels(w), pixels(1)})
                    .with_custom_background(theme::over_opacity(theme::text_secondary(), card_color(), 0.10))
                    .with_roundness(0.0f).with_debug_name(dbg + "_rule"));
        for (const std::string& ln : lines) {
            ++k;
            div(ctx, mk(block.ent(), k), ComponentConfig{}
                    .with_label(ln)
                    .with_size(ComponentSize{pixels(w), pixels(line_h)})
                    .with_margin(Margin{.top = pixels(k == 1 ? (h - line_h * static_cast<float>(lines.size())) * 0.5f : 0.0f)})
                    .with_transparent_bg().with_custom_text_color(theme::text_secondary())
                    .with_font_size(px).with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f).with_debug_name(dbg + "_" + std::to_string(k)));
        }
    }

    void row_name(UIContext<InputAction>& ctx, Entity& parent, int id,
                  const std::string& text, const std::string& dbg) {
        row_name_with(ctx, parent, id, text, std::string(), dbg);
    }

    void row_name_with(UIContext<InputAction>& ctx, Entity& parent, int id,
                       const std::string& text, const std::string& suffix,
                       const std::string& dbg);

    void anchor_control(Entity& control) {
        control.addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (rowFocused_) focusAnchor_ = control.id;
    }

    // "Reading width" -> "reading_width", for debug names.
    static std::string slug(const std::string& title) {
        std::string out;
        out.reserve(title.size());
        for (unsigned char c : title) {
            if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
            else if (!out.empty() && out.back() != '_') out.push_back('_');
        }
        while (!out.empty() && out.back() == '_') out.pop_back();
        return out;
    }

    int activated_index(int selectedIdx, int n) const {
        if (!rowActivate_ || n <= 0) return -1;
        return (std::max(0, selectedIdx) + 1) % n;
    }

    void render_station_layout_row(UIContext<InputAction>& ctx, Entity& parent,
                                   AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 138, "Station layout", "settings_station_layout_label");
        const bool station = Settings::get().get_station_layout();
        real_segmented(ctx, parent, 139, {"Classic", "Station"}, station ? 1 : 0,
                       "settings_station_layout",
                       [](int idx) { Settings::get().set_station_layout(idx == 1); });
        help_line(ctx, parent, 143,
                  "Station windows only. Cmd+1-9 selects workspaces; Alt+Cmd+1-9 selects tabs.",
                  "settings_station_layout_help");
    }

    void render_transcript_width_row(UIContext<InputAction>& ctx, Entity& parent,
                                     AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 140, "Transcript width", "settings_transcript_width_label");
        static constexpr const char* kIds[] = {"fit", "comfortable", "wide", "full"};
        static constexpr const char* kLabels[] = {"Fit to pane", "Comfortable", "Wide", "Full width"};
        const std::string& cur = Settings::get().get_transcript_width();
        int selected = 0;
        for (int i = 0; i < 4; ++i)
            if (cur == kIds[i]) selected = i;
        real_segmented(ctx, parent, 141, {kLabels[0], kLabels[1], kLabels[2], kLabels[3]}, selected,
                       "settings_transcript_width",
                       [](int idx) { Settings::get().set_transcript_width(kIds[idx]); });
    }

    void render_context_detail_row(UIContext<InputAction>& ctx, Entity& parent,
                                   AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 150, "Full context detail", "settings_context_detail_label");
        const bool on = Settings::get().get_context_detail();
        real_switch(ctx, parent, 151, on, "settings_context_detail",
                    [](bool v) { Settings::get().set_context_detail(v); });
    }

    void render_disclosure_chips_row(UIContext<InputAction>& ctx, Entity& parent,
                                     AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 155, "Tool, thinking and delivery chips",
                 "settings_disclosure_chips_label");
        const bool on = Settings::get().get_disclosure_chips_open();
        real_switch(ctx, parent, 156, on, "settings_disclosure_chips",
                    [](bool v) { Settings::get().set_disclosure_chips_open(v); });
        help_line(ctx, parent, 157,
                  "A conversation's own fold wins.",
                  "settings_disclosure_chips_help");
    }

    void render_theme_rotate_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app) {
        (void)app;
        const int secs = Settings::get().get_theme_rotate_secs();
        row_name(ctx, parent, 150, "Rotate app theme", "settings_theme_rotate_label");
        static const int kSecs[4] = {0, 15 * 60, 30 * 60, 60 * 60};
        int cur = secs <= 0 ? 0 : secs < 15 * 60 ? 1 : 0;
        for (int i = 0; i < 4; ++i) if (kSecs[i] == secs) cur = i;
        real_segmented(ctx, parent, 151, {"Off", "15m", "30m", "1h"}, cur,
                       "settings_theme_rotate",
                       [](int i) {
                           Settings::get().set_theme_rotate_secs(kSecs[i]);
                           theme_rotation::restart();
                       },
                       {"off", "15m", "30m", "1h"});
    }

    void render_font_row(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 6, "Font", "settings_font_label");
        const auto& options = hanabi::fonts::families();
        std::vector<std::string> labels, keys;
        const std::string active = hanabi::fonts::effective_family(
            Settings::get().get_font_choice());
        int cur = 0;
        for (size_t i = 0; i < options.size(); ++i) {
            labels.push_back(options[i].label);
            keys.push_back(options[i].key);
            if (options[i].key == active) cur = static_cast<int>(i);
        }
        real_segmented(ctx, parent, 7, labels, cur, "settings_font",
                       [keys](int i) { pick_font(keys[static_cast<size_t>(i)]); }, keys);
    }

    static std::size_t available_font_weight_count() {
        const std::string family = hanabi::fonts::effective_family(
            Settings::get().get_font_choice());
        std::size_t count = 0;
        for (const auto& option : hanabi::fonts::weights())
            if (hanabi::fonts::weight_available(family, option.key)) ++count;
        return count;
    }

    void render_font_weight_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 8, "Weight", "settings_font_weight_label");
        const std::string family = hanabi::fonts::effective_family(
            Settings::get().get_font_choice());
        const std::string active = hanabi::fonts::effective_weight(
            family, Settings::get().get_font_weight());
        std::vector<std::string> labels, keys;
        int cur = 0;
        for (const auto& o : hanabi::fonts::weights()) {
            if (!hanabi::fonts::weight_available(family, o.key)) continue;
            if (o.key == active) cur = static_cast<int>(keys.size());
            labels.push_back(o.label);
            keys.push_back(o.key);
        }
        real_segmented(ctx, parent, 9, labels, cur, "settings_font_weight",
                       [keys](int i) {
                           Settings::get().set_font_weight(keys[static_cast<size_t>(i)]);
                           queue_font_apply();
                       }, keys);
    }

    static void pick_font(const std::string& value) {
        auto& settings = Settings::get();
        settings.set_font_choice(value);
        if (!hanabi::fonts::weight_available(value, settings.get_font_weight()))
            settings.set_font_weight("regular");
        queue_font_apply();
    }

    static bool& pending_font() {
        static bool pending = false;
        return pending;
    }

    static void queue_font_apply() { pending_font() = true; }

    static void apply_pending_font() {
        if (!pending_font()) return;
        pending_font() = false;
        auto& fontMgr =
            afterhours::EntityHelper::get_singleton_cmp_enforce<
                afterhours::ui::FontManager>();
        auto& settings = Settings::get();
        hanabi::fonts::apply(fontMgr, settings.get_font_choice(),
                             settings.get_font_weight());
        hanabi::fonts::apply_code(fontMgr, settings.get_code_font(),
                                  settings.get_code_font_size());
        // Warm both side bases at the frame edge too. The transcript asks
        // for them every frame, and a design's weights shouldn't load in
        // the middle of laying out a bubble.
        hanabi::fonts::side_face(true, settings.get_user_font(),
                                 settings.get_side_font_weight(true));
        hanabi::fonts::side_face(false, settings.get_assistant_font(),
                                 settings.get_side_font_weight(false));
    }

    static std::uint64_t& disk_usage_cache() {
        static std::uint64_t bytes = 0;
        return bytes;
    }
    static bool& disk_usage_valid() {
        static bool valid = false;
        return valid;
    }
    static void invalidate_disk_usage() { disk_usage_valid() = false; }
    static std::uint64_t disk_usage_bytes() {
        if (!disk_usage_valid()) {
            disk_usage_cache() = api::disk_cache::total_bytes();
            disk_usage_valid() = true;
        }
        return disk_usage_cache();
    }

    // Human-readable byte size: B / KB / MB.
    static std::string human_bytes(std::uint64_t b) {
        char buf[32];
        if (b < 1024ull) std::snprintf(buf, sizeof(buf), "%llu B",
                                       (unsigned long long)b);
        else if (b < 1024ull * 1024)
            std::snprintf(buf, sizeof(buf), "%.1f KB", b / 1024.0);
        else if (b < 1024ull * 1024 * 1024)
            std::snprintf(buf, sizeof(buf), "%.1f MB", b / (1024.0 * 1024.0));
        else
            // Binary units: a cache at the 1 GiB cap reads "1.0 GB", not
            // "1.07 GB" or "1024.0 MB".
            std::snprintf(buf, sizeof(buf), "%.1f GB",
                          b / (1024.0 * 1024.0 * 1024.0));
        return buf;
    }

    // Cache row: on-disk transcript cache usage + a "Clear cache" button
    // (wired to the data layer's disk_cache::total_bytes()/wipe_all()).
    void render_cache_row(UIContext<InputAction>& ctx, Entity& parent,
                          AppComponent& app);

    // Data / export row (local-first idea #4): a "Data" section with the export
    // destination on the left and, hugging the right edge, the two things you
    // can do with it — choose where it goes, and send it there.
    // Writes every cached transcript to <destination>/*.md — user-owned,
    // survives a backend sunset. A transient "· exported N" note confirms.
    // The destination used to be ~/hanabi/threads and nothing else, which is a
    // fine default and a poor only-option: the whole point of the export is
    // that the copies are YOURS, and yours generally means "in the folder I
    // keep things in". "Choose…" opens the native folder picker
    // (native_pick_directory, NSOpenPanel) and the answer is remembered.
    void render_export_row(UIContext<InputAction>& ctx, Entity& parent,
                           AppComponent& app);

    // Where the export writes: the folder the user chose, or the built-in
    // default when they never chose one.
    static std::string& transfer_note() {
        static std::string s;
        return s;
    }
    static std::string& pending_import_path() {
        static std::string s;
        return s;
    }
    static std::vector<std::string>& pending_import_changes() {
        static std::vector<std::string> s;
        return s;
    }

    static void transfer_button(UIContext<InputAction>& ctx, Entity& row, int id, const char* label,
                                float w, const char* dbg, Margin margin, bool& out) {
        auto btn = button(ctx, mk(row, id),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(w), pixels(28)})
                .with_margin(margin)
                .with_custom_background(theme::over_opacity(theme::text_primary(), card_color(), 0.10))
                .with_custom_hover_bg(theme::button_hover_on(card_color()))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_debug_name(dbg));
        out = static_cast<bool>(btn);
    }

    Entity& transfer_row(UIContext<InputAction>& ctx, Entity& parent, int id, const char* title,
                         const char* titleDbg, const std::string& line, const char* lineDbg,
                         const char* rowDbg) {
        row_name(ctx, parent, id, title, titleDbg);
        auto row = div(ctx, mk(parent, id + 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kExportRowH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(rowDbg));
        anchor_control(row.ent());
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(line)
                .with_size(ComponentSize{percent(1.0f), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(lineDbg));
        auto buttons = div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(28)})
                .with_margin(Margin{.top = pixels(6)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(std::string(rowDbg) + "_buttons"));
        return buttons.ent();
    }

    void render_export_prefs_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app) {
        (void)app;
        static std::string s_note;
        const std::string line = s_note.empty()
            ? "Settings, shortcuts and templates. No tabs or drafts."
            : s_note;
        Entity& buttons = transfer_row(ctx, parent, 62, "Export settings to another Mac",
                                       "settings_export_prefs", line, "settings_export_prefs_line",
                                       "settings_export_prefs_row");
        bool exp = false;
        transfer_button(ctx, buttons, 1, "Export\xe2\x80\xa6", 92, "settings_export_prefs_btn", Margin{}, exp);
        if (exp || rowActivate_) {
            std::string picked;
            if (ask_for_directory(&picked)) s_note = export_settings_file(picked);
        }
    }

    void render_import_prefs_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app);

    static std::string export_settings_file(const std::string& dir) {
        const std::string path = hanabi::settings_transfer::export_path(dir);
        return Settings::get().export_to(path) ? "Exported to " + tilde(path)
                                               : "Couldn't write " + tilde(path);
    }

    static std::string import_settings_file(AppComponent& app, const std::string& path) {
        const std::string why = Settings::get().import_from(path);
        if (!why.empty()) return "Not imported: " + why;
        reapply_imported(app);
        return "Imported from " + tilde(path);
    }

    static void drain_reapply(AppComponent& app) {
        if (!app.requestSettingsReapply) return;
        app.requestSettingsReapply = false;
        reapply_imported(app);
    }

    static void reapply_imported(AppComponent& app) {
        auto& s = Settings::get();
        apply_accent(s.get_accent_choice());
        apply_highlight(s.get_highlight_choice());
        apply_theme(app, s.get_theme());
        queue_font_apply();
    }

    static bool ask_for_file(std::string* out) {
        if (const char* forced = std::getenv("HANABI_PICK_FILE_TEST");
            forced != nullptr && *forced != 0) {
            *out = forced;
            return true;
        }
        char buf[1024];
        if (!native_pick_file("Import", buf, sizeof(buf))) return false;
        *out = buf;
        return true;
    }

    static bool ask_for_photo(std::string* out) {
        if (const char* forced = std::getenv("HANABI_PICK_FILE_TEST");
            forced != nullptr && *forced != 0) {
            *out = forced;
            return true;
        }
        char buf[1024];
        if (!native_pick_file("Choose background photo", buf, sizeof(buf))) return false;
        *out = buf;
        return true;
    }

    static std::string export_destination() {
        const std::string& chosen = Settings::get().get_export_dir();
        return chosen.empty() ? api::disk_cache::export_dir() : chosen;
    }

    // A path as a person reads it: $HOME collapsed back to "~". The row is one
    // line and an absolute path under a long home directory pushes the buttons
    // off it.
    static std::string tilde(const std::string& path) {
        const char* home = std::getenv("HOME");
        if (home == nullptr || *home == 0) return path;
        const std::string h(home);
        if (path.rfind(h, 0) != 0) return path;
        return "~" + path.substr(h.size());
    }

    // Ask the user for a folder. Normally the native panel; when
    // HANABI_PICK_DIR_TEST is set it answers with that path instead, because a
    // modal NSOpenPanel is not in the widget tree and a scripted test that
    // clicked "Choose…" for real would hang against a panel nothing can
    // dismiss. Everything the answer touches — persistence, the row, where the
    // export actually lands — is then exercised for real; only the panel
    // itself stays manual.
    static bool ask_for_directory(std::string* out) {
        if (const char* forced = std::getenv("HANABI_PICK_DIR_TEST");
            forced != nullptr && *forced != 0) {
            *out = forced;
            return true;
        }
        char buf[1024];
        if (!native_pick_directory("Choose", buf, sizeof(buf))) return false;
        *out = buf;
        return true;
    }

    // Cache-limit options (label, bytes). 0 == Unlimited (no eviction).
    // Default is 1 GB (see Settings::cache_cap_bytes_).
    struct CapOption {
        const char* label;
        std::uint64_t bytes;
    };
    static constexpr CapOption kCapOptions[] = {
        {"100 MB", 100ull * 1024 * 1024},
        {"1 GB", 1024ull * 1024 * 1024},
        {"10 GB", 10ull * 1024ull * 1024 * 1024},
        {"Unlimited", 0},
    };

    // Cache-limit row: a segmented control (100 MB / 1 GB / 10 GB / Unlimited)
    // that caps the on-disk transcript cache. Persisted via Settings; changing
    // it immediately trims the cache to the new cap so the effect is visible.
    void render_cache_limit_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 40, "Maximum on disk", "settings_cache_limit_label");
        const std::uint64_t current = Settings::get().get_cache_cap_bytes();
        int cur = 1;
        for (int i = 0; i < 4; ++i) if (kCapOptions[i].bytes == current) cur = i;
        real_segmented(ctx, parent, 41,
                       {kCapOptions[0].label, kCapOptions[1].label,
                        kCapOptions[2].label, kCapOptions[3].label},
                       cur, "settings_cache_limit",
                       [](int i) { apply_cache_cap(kCapOptions[i].bytes); });
        help_line(ctx, parent, 42, "Cached conversations only.",
                  "settings_cache_scope");
    }

    static void apply_cache_cap(std::uint64_t bytes) {
        Settings::get().set_cache_cap_bytes(bytes);
        api::disk_cache::trim_to_cap(bytes);
        invalidate_disk_usage();
    }

    // ── Shared control helpers ─────────────────────────────────────────────
    // A REAL, working segmented control: N clickable segments, `selectedIdx`
    // highlighted (accent fill, like theme/font/cache-limit). Clicking segment
    // i invokes onPick(i). Used by every WIRED Behavior/Notifications row —
    // each persists locally + marks the sync-dirty flag through its onPick.
    template <typename Fn>
    void real_segmented(UIContext<InputAction>& ctx, Entity& parent,
                        int baseId, const std::vector<std::string>& labels,
                        int selectedIdx, const std::string& dbg, Fn onPick,
                        const std::vector<std::string>& suffixes = {}) {
        // A real track: black 22% at radius 6, accent 35% selection,
        // 11pt medium, 24pt hits, wrapping instead of overflowing.
        constexpr float kSegH = 24.0f;
        const float px = theme::type::DESIGN_BUTTON;
        const int n = static_cast<int>(labels.size());
        std::vector<float> widths;
        for (const std::string& l : labels)
            widths.push_back(std::min(content_w() - 4.0f,
                std::ceil(theme::text_px(l.c_str(), px, afterhours::colors::FontWeight::Medium)) + 16.0f));
        std::vector<std::vector<int>> lines; std::vector<float> lineW;
        for (int i = 0; i < n; ++i) {
            if (lines.empty() || lineW.back() + widths[static_cast<size_t>(i)] > content_w() - 4.0f) {
                lines.push_back({}); lineW.push_back(4.0f);
            }
            lines.back().push_back(i); lineW.back() += widths[static_cast<size_t>(i)];
        }
        const float groupW = lineW.empty() ? 0.0f : lineW[0];
        const bool beside = lines.size() == 1 && pendingRowLine_ != nullptr &&
                            pendingRowParent_ == &parent &&
                            !pendingStack_ && pendingTitleEnd_ + FormMetrics::controlGap + groupW <= content_w();
        Entity& host = beside ? *pendingRowLine_ : parent;
        const float stackedH = static_cast<float>(lines.size()) * kSegH +
            static_cast<float>(lines.empty() ? 0 : lines.size() - 1) * 6.0f + 12.0f;
        auto row = div(ctx, mk(host, beside ? 3 : baseId), ComponentConfig{}
                .with_size(ComponentSize{pixels(beside ? groupW : content_w()),
                                         pixels(beside ? pendingRowH_ : stackedH)})
                .with_margin(Margin{.left = pixels(beside ? content_w() - pendingTitleEnd_ - groupW : 0.0f)})
                .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
                .with_justify_content(JustifyContent::Center)
                .with_transparent_bg().with_roundness(0.0f).with_debug_name(dbg + "_row"));
        pendingRowLine_ = nullptr; anchor_control(row.ent());
        const theme::Color track = theme::over_opacity(theme::Color{0,0,0,255}, card_color(),
                                                       theme::opacity::kSegmentTrackBlack);
        for (size_t li = 0; li < lines.size(); ++li) {
            auto lineRow = div(ctx, mk(row.ent(), 80 + static_cast<int>(li)), ComponentConfig{}
                    .with_size(ComponentSize{pixels(beside ? groupW : content_w()), pixels(kSegH)})
                    .with_margin(Margin{.top = pixels(li ? 6.0f : 0.0f)})
                    .with_flex_direction(FlexDirection::Row).with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_justify_content(beside ? JustifyContent::FlexStart : JustifyContent::FlexEnd)
                    .with_transparent_bg().with_roundness(0.0f)
                    .with_debug_name(dbg + "_line_" + std::to_string(li)));
            auto group = div(ctx, mk(lineRow.ent(), 90), ComponentConfig{}
                    .with_size(ComponentSize{pixels(lineW[li]), pixels(kSegH)})
                    .with_flex_direction(FlexDirection::Row).with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_padding(Padding{.right = pixels(2), .left = pixels(2)})
                    .with_transparent_bg()
                    .with_on_draw_bg([track](RectangleType rc) {
                        const float u = hanabi::viewport::px(1.0f);
                        afterhours::draw_rectangle_rounded(
                            RectangleType{rc.x, rc.y + u, rc.width, rc.height - 2*u}, 6.0f/11.0f, 8, track);
                    })
                    .with_debug_name(dbg + (li ? "_group_" + std::to_string(li) : "_group")));
            for (int i : lines[li]) {
                const bool sel = i == selectedIdx;
                const theme::Color fill = theme::segment_selected_on(track);
                auto cfg = hanabi::ui::built_config(ComponentConfig{}
                    .with_label(labels[static_cast<size_t>(i)])
                    .with_size(ComponentSize{pixels(widths[static_cast<size_t>(i)]), pixels(kSegH)})
                    .with_transparent_bg().with_custom_hover_bg(theme::Color{0,0,0,0})
                    .with_custom_text_color(theme::text_primary()).with_font_size(px)
                    .with_font_weight(afterhours::colors::FontWeight::Medium)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center).with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_text_overflow(TextOverflow::Ellipsis).with_corner_radius(5.0f)
                    .with_debug_name(dbg + "_" + (suffixes.size() == labels.size() ? suffixes[static_cast<size_t>(i)] : std::to_string(i))));
                if (sel) cfg.with_on_draw_bg([fill](RectangleType rc) {
                        const float u = hanabi::viewport::px(1.0f);
                        afterhours::draw_rectangle_rounded(
                            RectangleType{rc.x, rc.y + 2*u, rc.width, rc.height - 4*u}, 0.5f, 8, fill);
                    });
                if (button(ctx, mk(group.ent(), i + 1), cfg)) onPick(i);
            }
        }
        const int stepped = activated_index(selectedIdx, n);
        if (stepped >= 0) onPick(stepped);
    }

    // 38x24, 20pt white knob. The library toggle hardcodes 52x28.
    template <typename Fn>
    void real_switch(UIContext<InputAction>& ctx, Entity& parent, int baseId,
                     bool on, const std::string& dbg, Fn onSet) {
        Entity& host = !pendingStack_ && pendingRowLine_ != nullptr && pendingRowParent_ == &parent
                           ? *pendingRowLine_ : parent;
        const bool beside = &host != &parent;
        pendingRowLine_ = nullptr;
        auto row = div(ctx, mk(host, beside ? 3 : baseId), ComponentConfig{}
                .with_size(ComponentSize{pixels(beside ? 38.0f : content_w()),
                                         pixels(beside ? pendingRowH_ : 36.0f)})
                .with_margin(Margin{.left = pixels(beside ? std::max(0.0f, content_w() - pendingTitleEnd_ - 38.0f) : 0.0f)})
                .with_flex_direction(FlexDirection::Row).with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center).with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg().with_roundness(0.0f).with_debug_name(dbg + "_row"));
        auto wrap = div(ctx, mk(row.ent(), 1), ComponentConfig{}
                .with_size(ComponentSize{pixels(38), pixels(24)})
                .with_transparent_bg().with_roundness(0.0f).with_debug_name(dbg));
        const theme::Color trackC = on ? theme::Color{52,120,246,255} : theme::switch_off_track();
        auto track = button(ctx, mk(wrap.ent(), 1), ComponentConfig{}
                .with_size(ComponentSize{pixels(38), pixels(24)})
                .with_transparent_bg().with_custom_hover_bg(theme::Color{0,0,0,0})
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_on_draw_fg([on, trackC](RectangleType rc) {
                    const float u = hanabi::viewport::px(1.0f);
                    afterhours::draw_rectangle_rounded(rc, 1.0f, 12, trackC);
                    const float d = 20.0f * u;
                    const float x = on ? rc.x + rc.width - d - 2*u : rc.x + 2*u;
                    afterhours::draw_circle(static_cast<int>(x + d*0.5f),
                        static_cast<int>(rc.y + rc.height*0.5f), d*0.5f,
                        theme::Color{255,255,255,255});
                })
                .with_roundness(0.0f).with_debug_name(dbg + "_track"));
        hanabi::a11y::set_name(track.ent(), rowTitle_ + (on ? ", on" : ", off"),
                               hanabi::a11y::Role::Checkbox);
        if (rowFocused_) focusAnchor_ = track.ent().id;
        if (track) onSet(!on);
        const int stepped = activated_index(on ? 1 : 0, 2);
        if (stepped >= 0 && !track) onSet(stepped == 1);
    }

    void render_yap_row(UIContext<InputAction>& ctx, Entity& parent,
                        AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 100, "Yap level", "settings_yap_label");
        const int cur = Settings::get().get_yap_level();
        real_segmented(ctx, parent, 101, {"No yapping", "A little", "Full"},
                       cur, "settings_yap",
                       [](int i) { Settings::get().set_yap_level(i); });
    }

    // Auto-archive after N days. WIRED: a small set of preset day-counts as a
    // segmented control; the selection persists locally + syncs (autoArchiveDays).
    void render_autoarchive_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 110, "Auto-archive", "settings_autoarchive_label");
        static const int kDays[] = {0, 5, 14, 30};
        const int cur = Settings::get().get_auto_archive_days();
        int selIdx = 1;  // default highlight = 5 days if no exact match
        for (int i = 0; i < 4; ++i)
            if (kDays[i] == cur) selIdx = i;
        real_segmented(ctx, parent, 111,
                       {"Never", "5 days", "14 days", "30 days"}, selIdx,
                       "settings_autoarchive",
                       [](int i) {
                           Settings::get().set_auto_archive_days(kDays[i]);
                       });
    }

    // How long a thread sits quiet before the idle rule settles it.
    // A stepper rather than presets, because the range is the point:
    // a day and three months are both reasonable answers, and the
    // switch above is what turns the rule on at all.
    void render_auto_settle_days_row(UIContext<InputAction>& ctx,
                                     Entity& parent, AppComponent& app) {
        (void)app;
        row_name(ctx, parent, row_element_id(), "Days before auto-settle",
                 "settings_auto_settle_days");
        const int days = Settings::get().get_auto_settle_days();
        real_stepper(ctx, parent, row_element_id(1),
                     std::to_string(days) + (days == 1 ? " day" : " days"),
                     days > hanabi::settlement::kMinIdleDays,
                     days < hanabi::settlement::kMaxIdleDays,
                     "settings_auto_settle_days", [](int dir) {
                         auto& s = Settings::get();
                         s.set_auto_settle_days(s.get_auto_settle_days() + dir);
                     });
    }

    // The archive as a page you can search, grouped by Space. The
    // sidebar's Archived shelf pages fifty rows at a time in activity
    // order, which is the right shape for "what did I just file" and
    // the wrong one for "where is that thread from March". Most of the
    // archive is cold, so the list is gathered once per catalog change
    // rather than scanned on every frame Settings stands open.
    void render_archived_threads_row(UIContext<InputAction>& ctx,
                                     Entity& parent, AppComponent& app) {
        row_name(ctx, parent, row_element_id(), "Archived threads",
                 "settings_archived_threads");
        pendingRowLine_ = nullptr;
        const std::string key =
            std::to_string(app.sessionCatalogRevision) + ":" +
            std::to_string(app.coldSessions.generation()) + ":" +
            std::to_string(app.spacesRevision);
        if (key != archivedRowsKey_) {
            archivedRowsKey_ = key;
            archivedRows_.clear();
            const auto group_of = [&app](const api::SessionSummary& s) {
                if (s.space_group.rfind("space:", 0) != 0)
                    return std::string("Personal");
                for (const auto& sp : app.spaces)
                    if (sp.id == s.space_group.substr(6))
                        return sp.name.empty() ? std::string("Space") : sp.name;
                return std::string("Space");
            };
            const auto take = [&](const api::SessionSummary& s) {
                if (s.parent_id.empty() && model::is_archived(s))
                    archivedRows_.push_back({s.id, s.title, group_of(s),
                                             s.updated_at});
            };
            for (const auto& s : app.sessions) take(s);
            app.scan_cold(take);
            std::sort(archivedRows_.begin(), archivedRows_.end(),
                      [](const ArchivedRow& a, const ArchivedRow& b) {
                          if (a.group != b.group) return a.group < b.group;
                          if (a.updated != b.updated) return a.updated > b.updated;
                          return a.id < b.id;
                      });
        }
        auto chrome = hanabi::surface::field(content_w(), 11, 28.0f);
        chrome.with_corner_radius(6.0f).with_margin(Margin{.bottom = pixels(8)});
        auto field = hanabi::ui::edged_text_input(
            ctx, mk(parent, row_element_id(1)), archivedQuery_, chrome,
            "settings_archived_search", theme::type::MD, "Search archived");
        hanabi::a11y::set_name(field.ent(), "Search archived threads");
        anchor_control(field.ent());
        const auto low = [](std::string s) {
            for (char& c : s)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        };
        const std::string q = low(archivedQuery_);
        std::vector<const ArchivedRow*> shown;
        for (const auto& r : archivedRows_)
            if (q.empty() || low(r.title).find(q) != std::string::npos ||
                low(r.group).find(q) != std::string::npos)
                shown.push_back(&r);
        auto list = div(ctx, mk(parent, row_element_id(2)),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_archived_list"));
        int at = 0;
        if (shown.empty()) {
            div(ctx, mk(list.ent(), ++at),
                ComponentConfig{}
                    .with_label(archivedRows_.empty()
                                    ? "Nothing archived."
                                    : "No archived thread matches that search.")
                    .with_size(ComponentSize{pixels(content_w()), pixels(24)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("settings_archived_empty"));
            return;
        }
        // Forty rows, and the count says what the search is holding
        // back. Drawing the whole archive would make Settings pay for
        // history every frame, which is what the cold catalog exists
        // to avoid.
        constexpr std::size_t kCap = 40;
        std::string group;
        for (std::size_t i = 0; i < std::min(kCap, shown.size()); ++i) {
            const ArchivedRow& r = *shown[i];
            if (r.group != group) {
                group = r.group;
                div(ctx, mk(list.ent(), ++at),
                    ComponentConfig{}
                        .with_label(group)
                        .with_size(ComponentSize{pixels(content_w()), pixels(22)})
                        .with_margin(Margin{.top = pixels(i == 0 ? 0.0f : 8.0f)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_font_weight(theme::type::EMPHASIS)
                        .with_alignment(TextAlignment::Left)
                        .with_roundness(0.0f)
                        .with_debug_name("settings_archived_group"));
            }
            auto row = div(ctx, mk(list.ent(), ++at),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(content_w()), pixels(30)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("settings_archived_row_" + r.id));
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(r.title.empty() ? "Untitled thread" : r.title)
                    .with_size(ComponentSize{pixels(content_w() - 100.0f), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::MD)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("settings_archived_title_" + r.id));
            auto back = button(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_label("Unarchive")
                    .with_size(ComponentSize{pixels(92), pixels(24)})
                    .with_margin(Margin{.left = pixels(8)})
                    .with_custom_background(
                        theme::over_opacity(theme::text_primary(), card_color(), 0.08))
                    .with_custom_hover_bg(theme::button_hover_on(card_color()))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::DESIGN_BUTTON)
                    .with_font_weight(afterhours::colors::FontWeight::Medium)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_debug_name("settings_unarchive_" + r.id));
            if (back)
                app.lifecycle.ask_one(hanabi::lifecycle::Verb::Unarchive, r.id);
        }
        if (shown.size() > kCap)
            div(ctx, mk(list.ent(), ++at),
                ComponentConfig{}
                    .with_label(std::to_string(shown.size() - kCap) +
                                " more. Search to narrow the archive.")
                    .with_size(ComponentSize{pixels(content_w()), pixels(24)})
                    .with_margin(Margin{.top = pixels(6)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("settings_archived_more"));
    }

    // Memory backend: Traditional vs Hindsight. WIRED locally (persists +
    // syncs the choice as memoryBackend). Note: Hindsight is admin-gated
    // server-side, but the client-local preference is safe to store either way.
    void render_memory_backend_row(UIContext<InputAction>& ctx, Entity& parent,
                                   AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 120, "Memory backend", "settings_memory_label");
        const bool hind =
            (Settings::get().get_memory_backend() == "hindsight");
        real_segmented(ctx, parent, 121, {"Traditional", "Enhanced"},
                       hind ? 1 : 0, "settings_memory",
                       [](int i) {
                           Settings::get().set_memory_backend(
                               i == 1 ? "hindsight" : "traditional");
                       });
    }

    void render_default_model_row(UIContext<InputAction>& ctx, Entity& parent,
                                  AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 500, "Default model", "settings_default_model");
        const auto& models = hanabi::models::all();
        const std::string current = Settings::get().get_default_model();
        std::vector<std::string> labels;
        labels.reserve(models.size());
        for (const auto& m : models) labels.emplace_back(m.name);
        int selected = 0;
        for (std::size_t i = 0; i < models.size(); ++i)
            if (models[i].id == current) selected = static_cast<int>(i);
        radio_list(ctx, parent, 501, labels, selected, "settings_default_model",
                   [](int i) {
                       Settings::get().set_default_model(
                           std::string(hanabi::models::all()
                                           [static_cast<std::size_t>(i)]
                                               .id));
                   });
    }

    void render_default_effort_row(UIContext<InputAction>& ctx, Entity& parent,
                                   AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 530, "Thinking effort", "settings_default_effort");
        const auto& levels = hanabi::effort::all();
        std::vector<std::string> labels;
        labels.reserve(levels.size());
        for (const auto& l : levels) labels.emplace_back(l.name);
        const std::size_t at =
            hanabi::effort::index_of(Settings::get().get_default_effort());
        const int selected = at < levels.size()
                                 ? static_cast<int>(at)
                                 : static_cast<int>(hanabi::effort::index_of(
                                       hanabi::effort::default_id()));
        real_segmented(ctx, parent, 531, labels, selected,
                       "settings_default_effort", [](int i) {
                           Settings::get().set_default_effort(std::string(
                               hanabi::effort::all()
                                   [static_cast<std::size_t>(i)]
                                       .id));
                       });
    }

    void render_slash_commands_row(UIContext<InputAction>& ctx, Entity& parent,
                                   AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 540, "Slash commands", "settings_slash");
        const auto& commands = hanabi::slash::all();
        for (std::size_t i = 0; i < commands.size(); ++i) {
            const auto& c = commands[i];
            std::string verb = "/" + std::string(c.name);
            if (!c.arg.empty()) verb += " " + std::string(c.arg);
            std::string line = verb + "  \xc2\xb7  " + std::string(c.blurb);
            auto row = div(ctx, mk(parent, 541 + static_cast<int>(i)),
                ComponentConfig{}
                    .with_label(line)
                    .with_size(ComponentSize{
                        pixels(content_w()),
                        pixels(32)})
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::MD)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("settings_slash_" + std::string(c.name)));
            if (i == 0) anchor_control(row.ent());
        }
    }

    // Saved templates (ui/composer_templates.h): the list, each with Remove,
    // then a name and a text field and Save. A refused Save says why under
    // the fields and keeps what was typed.
    // Settings > Memory (the reference's 0.8.4): the viewer's personal memory
    // as a folder of files -- browse, open, edit, save, create. Requests go
    // through MemoryPage; MemorySystem runs them off the frame.
    void render_memory_files_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app);

    void render_templates_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app);

    // A picker: the chosen value at the trailing edge with a chevron,
    // checkmark rows under it while it's open. Nine models as nine
    // full-width pills was a wall; this is the grouped form's control.
    template <typename Fn>
    void radio_list(UIContext<InputAction>& ctx, Entity& parent, int baseId,
                    const std::vector<std::string>& labels, int selectedIdx,
                    const std::string& dbg, Fn onPick) {
        const int n = static_cast<int>(labels.size());
        if (n == 0) return;
        const int cur = std::clamp(selectedIdx, 0, n - 1);
        const std::string value = labels[static_cast<size_t>(cur)];
        const float px = theme::type::MD;
        const float w = std::min(280.0f, std::max(90.0f,
            std::ceil(theme::text_px(value.c_str(), px)) + 42.0f));
        const bool beside = pendingRowLine_ != nullptr && pendingRowParent_ == &parent &&
                            !pendingStack_ && pendingTitleEnd_ + FormMetrics::controlGap + w <= content_w();
        Entity& host = beside ? *pendingRowLine_ : parent;
        auto row = div(ctx, mk(host, beside ? 3 : baseId),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(beside ? w : content_w()),
                                         pixels(beside ? pendingRowH_ : 36.0f)})
                .with_margin(Margin{.left = pixels(beside ? content_w() - pendingTitleEnd_ - w : 0.0f)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_picker_row"));
        pendingRowLine_ = nullptr;
        const bool open = openPicker_ == dbg;
        auto btn = button(ctx, mk(row.ent(), 1),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(std::min(w, content_w())), pixels(26)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{})
                .with_custom_background(theme::over_opacity(theme::text_primary(), card_color(), 0.08))
                .with_custom_hover_bg(theme::button_hover_on(card_color()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_on_draw_fg([](RectangleType rc) {
                    const float u = hanabi::viewport::px(1.0f);
                    const float cx = rc.x + rc.width - 14.0f * u;
                    const float cy = rc.y + rc.height * 0.5f;
                    const theme::Color c = theme::text_secondary();
                    afterhours::draw_line_ex(afterhours::vec2{cx - 4*u, cy - 2*u},
                                             afterhours::vec2{cx, cy + 2*u}, 1.4f*u, c);
                    afterhours::draw_line_ex(afterhours::vec2{cx, cy + 2*u},
                                             afterhours::vec2{cx + 4*u, cy - 2*u}, 1.4f*u, c);
                })
                .with_corner_radius(6.0f)
                .with_debug_name(dbg + "_picker"));
        div(ctx, mk(btn.ent(), 1),
            ComponentConfig{}
                .with_label(value)
                .with_size(ComponentSize{pixels(std::max(40.0f, std::min(w, content_w()) - 30.0f)), pixels(26)})
                .with_margin(Margin{.left = pixels(10)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(px)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_ignore_pointer_events()
                .with_debug_name(dbg + "_value"));
        anchor_control(btn.ent());
        hanabi::a11y::set_name(btn.ent(), rowTitle_ + ", " + value);
        if (btn) openPicker_ = open ? std::string() : dbg;
        if (open && !btn) {
            auto col = div(ctx, mk(parent, baseId + 500),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(content_w()),
                                             pixels(36.0f * static_cast<float>(n) + 8.0f)})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_padding(Padding{.top = pixels(4), .bottom = pixels(4)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name(dbg + "_list"));
            for (int i = 0; i < n; ++i) {
                const bool sel = i == cur;
                auto item = button(ctx, mk(col.ent(), i + 1),
                    ComponentConfig{}

                        .with_size(ComponentSize{pixels(content_w()), pixels(36)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_align_items(AlignItems::Center)
                        .with_padding(Padding{})
                        .with_custom_background(sel ? theme::over_opacity(theme::text_primary(), card_color(), 0.07)
                                                    : card_color())
                        .with_custom_hover_bg(theme::button_hover_on(card_color()))
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_on_draw_fg([sel](RectangleType rc) {
                            if (!sel) return;
                            const float u = hanabi::viewport::px(1.0f);
                            const float x = rc.x + 26.0f * u;
                            const float cy = rc.y + rc.height * 0.5f;
                            const theme::Color c = theme::accent();
                            afterhours::draw_line_ex(afterhours::vec2{x - 5*u, cy},
                                                     afterhours::vec2{x - 1.5f*u, cy + 4*u}, 1.8f*u, c);
                            afterhours::draw_line_ex(afterhours::vec2{x - 1.5f*u, cy + 4*u},
                                                     afterhours::vec2{x + 6*u, cy - 5*u}, 1.8f*u, c);
                        })
                        .with_corner_radius(6.0f)
                        .with_debug_name(dbg + "_" + std::to_string(i)));
                div(ctx, mk(item.ent(), 1),
                    ComponentConfig{}
                        .with_label(labels[static_cast<size_t>(i)])
                        .with_size(ComponentSize{pixels(std::max(40.0f, content_w() - 48.0f)), pixels(36)})
                        .with_margin(Margin{.left = pixels(42)})
                        .with_align_items(AlignItems::Center)
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_primary())
                        .with_font_size(px)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_roundness(0.0f)
                        .with_ignore_pointer_events()
                        .with_debug_name(dbg + "_label_" + std::to_string(i)));
                if (item) { openPicker_.clear(); onPick(i); }
            }
        }
        const int stepped = activated_index(cur, n);
        if (stepped >= 0) onPick(stepped);
    }

    void render_sort_order_row(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 602, "Sort threads by", "settings_sort_order_label");
        const std::string& order = Settings::get().get_sort_order();
        const int idx = order == "oldest" ? 1 : order == "newest" ? 2 : 0;
        real_segmented(ctx, parent, 603, {"Recent activity", "Oldest first", "Newest first"},
                       idx, "settings_sort_order", [](int i) {
                           static constexpr const char* kOrders[] = {"activity", "oldest",
                                                                     "newest"};
                           Settings::get().set_sort_order(kOrders[i]);
                       });
    }

    // How the sidebar sections threads (the reference's Group by): Space
    // (the server Space, else workspace folder), Folder, Status (Pinned and
    // Recents only) or None (one list).
    void render_group_by_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 606, "Group threads by", "settings_group_by_label");
        const std::string g = Settings::get().get_session_grouping();
        const int idx = g == "folder" ? 1 : g == "status" ? 2 : g == "origin" ? 3
                      : g == "node" ? 4 : g == "flat" ? 5 : 0;
        // Origin (the reference's Group by Origin): one section per place a
        // thread was started -- chat, cli, the server, web...
        real_segmented(ctx, parent, 607, {"Space", "Folder", "Status", "Origin", "Node", "None"},
                       idx, "settings_group_by", [](int i) {
                           static constexpr const char* kNames[] = {"space", "folder", "status",
                                                                    "origin", "node", "flat"};
                           Settings::get().set_session_grouping(kNames[i]);
                       });
    }

    // "Only ungrouped": just the threads in no section. Under Status and
    // None there is no such bucket, so the row says why and does nothing --
    // a control that silently does nothing is the worse of the two.
    void render_only_ungrouped_row(UIContext<InputAction>& ctx, Entity& parent,
                                   AppComponent& app) {
        (void)app;
        const auto g = model::grouping_from(Settings::get().get_session_grouping());
        const bool offerable = model::grouping_has_ungrouped(g);
        row_name_with(ctx, parent, 608, "Only threads in no group",
                      offerable ? std::string()
                                : (g == model::Grouping::Status
                                       ? std::string(" \xe2\x80\x94 every thread has a status")
                                       : g == model::Grouping::Origin
                                       ? std::string(" \xe2\x80\x94 every thread has an origin")
                                       : g == model::Grouping::Node
                                       ? std::string(" \xe2\x80\x94 a thread with no node is its own group")
                                       : std::string(" \xe2\x80\x94 nothing is grouped")),
                      "settings_only_ungrouped_label");
        const bool on = offerable && Settings::get().get_only_ungrouped();
        real_switch(ctx, parent, 609, on, "settings_only_ungrouped", [offerable](bool v) {
            if (offerable) Settings::get().set_only_ungrouped(v);
        });
    }

    // Find: where a fresh Cmd+F lands. Off (the default) is the oldest match
    // and Cmd+G walks newer; on is the newest match and Cmd+G walks older.
    void render_diff_cards_row(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 782, "Diffs draw as diff cards", "settings_diff_cards_label");
        const bool on = Settings::get().get_diff_cards();
        real_switch(ctx, parent, 783, on, "settings_diff_cards",
                    [](bool v) { Settings::get().set_diff_cards(v); });
    }

    // Split puts the old file beside the new one; the colours and the
    // whitespace switch apply to every diff Hanabi draws, not just cards.
    void render_diff_layout_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app) {
        (void)app;
        row_name(ctx, parent, row_element_id(), "Diff layout", "settings_diff_layout_label");
        real_segmented(ctx, parent, row_element_id(1), {"Stacked", "Split"},
                       Settings::get().get_diff_layout() == "split" ? 1 : 0,
                       "settings_diff_layout", [](int i) {
                           Settings::get().set_diff_layout(i == 1 ? "split" : "stacked");
                       });
    }

    void render_diff_hide_whitespace_row(UIContext<InputAction>& ctx, Entity& parent,
                                         AppComponent& app) {
        (void)app;
        row_name(ctx, parent, row_element_id(), "Hide whitespace changes",
                 "settings_diff_hide_whitespace_label");
        real_switch(ctx, parent, row_element_id(1), Settings::get().get_diff_hide_whitespace(),
                    "settings_diff_hide_whitespace",
                    [](bool v) { Settings::get().set_diff_hide_whitespace(v); });
    }

    void render_diff_colors_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app) {
        (void)app;
        row_name(ctx, parent, row_element_id(), "Diff colors", "settings_diff_colors_label");
        real_segmented(ctx, parent, row_element_id(1), {"Red and green", "Blue and orange"},
                       Settings::get().get_diff_colors() == "blue_orange" ? 1 : 0,
                       "settings_diff_colors", [](int i) {
                           Settings::get().set_diff_colors(i == 1 ? "blue_orange" : "red_green");
                       });
    }

    void render_changed_file_rows_row(UIContext<InputAction>& ctx, Entity& parent,
                                      AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 780, "Changed-file rows", "settings_changed_file_rows_label");
        const bool on = Settings::get().get_changed_file_rows();
        real_switch(ctx, parent, 781, on, "settings_changed_file_rows",
                    [](bool v) { Settings::get().set_changed_file_rows(v); });
    }

    void render_send_chords_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app) {
        (void)app;
        const bool on = Settings::get().get_send_chords();
        row_name_with(ctx, parent, 778, "Send chords (experiment)",
                      on ? std::string("   \xc2\xb7   hover Send to see them")
                         : std::string(),
                      "settings_send_chords_label");
        real_switch(ctx, parent, 779, on, "settings_send_chords",
                    [](bool v) { Settings::get().set_send_chords(v); });
    }

    // The standing boundary. Steer is the default because it doesn't stop
    // the work in progress; Interrupt now keeps the old feel for anyone
    // who wants it, and stays on this Mac.
    void render_apply_mode_row(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 784, "Apply my next message", "settings_apply_mode_label");
        const std::string mode = Settings::get().get_apply_mode();
        real_segmented(ctx, parent, 785,
                       {"After tool round", "End of turn", "Interrupt now (This Mac only)"},
                       mode == "end_of_turn" ? 1 : mode == "interrupt" ? 2 : 0,
                       "settings_apply_mode", [](int i) {
                           Settings::get().set_apply_mode(
                               i == 1 ? "end_of_turn" : i == 2 ? "interrupt"
                                                               : "after_tool_round");
                       });
    }

    void render_find_newest_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 600, "Start from the newest match",
                 "settings_find_newest_label");
        const bool on = Settings::get().get_find_newest_first();
        real_switch(ctx, parent, 601, on, "settings_find_newest",
                    [](bool v) { Settings::get().set_find_newest_first(v); });
    }

    void render_auto_name_threads_row(UIContext<InputAction>& ctx, Entity& parent,
                                      AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 602, "Name new threads automatically",
                 "settings_auto_name_threads_label");
        const bool on = Settings::get().get_auto_name_threads();
        real_switch(ctx, parent, 603, on, "settings_auto_name_threads",
                    [](bool v) { Settings::get().set_auto_name_threads(v); });
    }

    void render_timestamps_row(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 136, "Timestamps", "settings_timestamps_label");
        const bool on = Settings::get().get_show_timestamps();
        real_switch(ctx, parent, 137, on,
                    "settings_timestamps",
                    [](bool v) { Settings::get().set_show_timestamps(v); });
    }

    // Which key sends. Return by default; Cmd+Return for people who would
    // rather Return stayed harmless. WIRED: persists locally (send_key), no
    // sync — the backend payload has no field for it.
    void render_send_key_row(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 138, "Send with", "settings_send_key_label");
        const bool cmdReturn =
            Settings::get().get_send_key() == hanabi::kSendKeyCmdReturn;
        real_segmented(ctx, parent, 139, {"Return", "Cmd+Return"},
                       cmdReturn ? 1 : 0, "settings_send_key",
                       [](int i) {
                           Settings::get().set_send_key(
                               i == 1 ? hanabi::kSendKeyCmdReturn
                                      : hanabi::kSendKeyReturn);
                       });
    }

    void render_shortcut_editor_row(UIContext<InputAction>& ctx, Entity& parent,
                                    AppComponent& app) {
        row_name(ctx, parent, 140, "All shortcuts", "settings_shortcuts_label");
        if (action_button(ctx, parent, 141, "Show\xe2\x80\xa6",
                          "settings_open_shortcuts")) {
            app.requestCloseActiveTab = true;
            app.showSettings = false;
            app.showShortcuts = true;
            app.shortcutRecording = -1;
            app.shortcutMessage.clear();
        }
    }

    // Sub-agent chips in the transcript rollup: hide the finished ones, or
    // list them all. Global, and local-only — how much of a thread's helper
    // work this machine wants to read is not a preference another device wants
    // pushed onto it.
    void render_subagents_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 142, "Finished sub-agents",
                 "settings_subagents_label");
        const bool on = Settings::get().get_show_finished_subagents();
        real_switch(ctx, parent, 143, on, "settings_subagents",
                    [](bool v) { Settings::get().set_show_finished_subagents(v); });
    }

    // Date dividers: the day row above the first message of a new calendar
    // day. Off is not cosmetic — the row is dropped from the item list, so it
    // is neither measured nor drawn.
    void render_date_dividers_row(UIContext<InputAction>& ctx, Entity& parent,
                                  AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 144, "Date dividers", "settings_dates_label");
        const bool on = Settings::get().get_show_date_dividers();
        real_switch(ctx, parent, 145, on,
                    "settings_dates",
                    [](bool v) { Settings::get().set_show_date_dividers(v); });
    }

    // Reasoning blocks. Hidden drops the "Thought for a moment" rows from the
    // transcript entirely; the answer they sit above is untouched.
    void render_reasoning_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 146, "Reasoning", "settings_reasoning_label");
        const bool on = Settings::get().get_show_reasoning();
        real_switch(ctx, parent, 147, on, "settings_reasoning",
                    [](bool v) { Settings::get().set_show_reasoning(v); });
    }

    void render_tool_calls_row(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app) {
        (void)app;
        row_name(ctx, parent, row_element_id(), "Tool calls in chat",
                 "settings_tool_calls_label");
        static constexpr const char* kIds[] = {"show_all", "hide_successful",
                                               "hide_all", "zen"};
        const std::string& cur = Settings::get().get_tool_calls_in_chat();
        int selected = 0;
        for (int i = 0; i < 4; ++i)
            if (cur == kIds[i]) selected = i;
        real_segmented(ctx, parent, row_element_id(1),
                       {"Show all", "Hide successful", "Hide all", "Zen"},
                       selected, "settings_tool_calls",
                       [](int idx) { Settings::get().set_tool_calls_in_chat(kIds[idx]); },
                       {"show_all", "hide_successful", "hide_all", "zen"});
    }

    void render_response_streaming_row(UIContext<InputAction>& ctx,
                                       Entity& parent, AppComponent& app) {
        (void)app;
        row_name(ctx, parent, row_element_id(), "Response streaming",
                 "settings_response_streaming_label");
        static constexpr const char* kIds[] = {"live", "paragraph", "turn"};
        const std::string& cur = Settings::get().get_response_streaming();
        int selected = 0;
        for (int i = 0; i < 3; ++i)
            if (cur == kIds[i]) selected = i;
        real_segmented(ctx, parent, row_element_id(1),
                       {"As it arrives", "Finished paragraphs", "Whole turn"},
                       selected, "settings_response_streaming",
                       [](int idx) { Settings::get().set_response_streaming(kIds[idx]); },
                       {"live", "paragraph", "turn"});
    }

    // Long messages: fold a very long one behind a "Show more" button, or
    // render every one at full length.
    void render_foldlong_row(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 148, "Long messages", "settings_foldlong_label");
        const bool on = Settings::get().get_fold_long_messages();
        real_switch(ctx, parent, 149, on, "settings_foldlong",
                    [](bool v) { Settings::get().set_fold_long_messages(v); });
    }

    // ── Notifications group ────────────────────────────────────────────────
    // Notification sound: Off / Ping. WIRED: persists locally (notificationSound)
    // + syncs.
    void render_notification_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app) {
        (void)app;
        const bool master = Settings::get().get_notifications_enabled();
        row_name_with(ctx, parent, 130, "Play a sound",
                      master ? std::string()
                             : std::string("   \xc2\xb7   notifications are off"),
                      "settings_notif_label");
        const bool on = Settings::get().get_notification_sound();
        real_switch(ctx, parent, 131, on, "settings_notif",
                    [master](bool v) {
                        if (master) Settings::get().set_notification_sound(v);
                    });
    }

    // Quiet hours: a window when nothing may fire. Presets rather than a time
    // picker — the UI has no clock control, and a wrong custom window silences
    // you without telling you. Stored as minutes so a real picker can replace
    // these without migrating anyone's settings.
    struct QuietPreset {
        const char* label;
        int start;
        int end;
    };
    static constexpr std::array<QuietPreset, 4> kQuietPresets{{
        {"Off", 0, 0},
        {"10pm-8am", 22 * 60, 8 * 60},
        {"11pm-7am", 23 * 60, 7 * 60},
        {"6pm-9am", 18 * 60, 9 * 60},
    }};

    // The icon set the status marks are drawn in (the reference's Icons:
    // Normal / Faces; reference_gaps.md D51).
    void render_icon_set_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 740, "Icons", "settings_icon_set_label");
        const bool faces = Settings::get().get_icon_set() == "faces";
        real_segmented(ctx, parent, 741, {"Normal", "Faces"}, faces ? 1 : 0, "settings_icon_set",
                       [](int i) { Settings::get().set_icon_set(i == 1 ? "faces" : "normal"); });
    }

    void render_line_spacing_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 240, "Line spacing", "settings_line_spacing");
        const int percent = Settings::get().get_line_spacing();
        real_stepper(ctx, parent, 241, std::to_string(percent) + "%",
                     percent > hanabi::line_spacing::kMin,
                     percent < hanabi::line_spacing::kMax, "settings_line_spacing",
                     [](int dir) {
                         auto& s = Settings::get();
                         s.set_line_spacing(dir < 0 ? hanabi::line_spacing::stepped_down(s.get_line_spacing())
                                                    : hanabi::line_spacing::stepped_up(s.get_line_spacing()));
                     });
    }


    // The whole reading size, which the zoom commands used to own alone.
    // A reader whose text sat at 90% could see that it was smaller and
    // nowhere what it was, and a settings file can now write the value,
    // so the sheet has to be able to show it and move it back.
    void render_text_size_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 780, "Text size", "settings_text_size");
        const double scale = Settings::get().get_text_scale();
        const int percent = static_cast<int>(std::lround(scale * 100.0));
        real_stepper(ctx, parent, 781, std::to_string(percent) + "%",
                     scale > hanabi::text_zoom::kMin,
                     scale < hanabi::text_zoom::kMax, "settings_text_size",
                     [](int dir) {
                         auto& s = Settings::get();
                         s.set_text_scale(dir < 0
                                              ? hanabi::text_zoom::zoomed_out(s.get_text_scale())
                                              : hanabi::text_zoom::zoomed_in(s.get_text_scale()));
                     });
    }

    template <typename Fn>
    void real_stepper(UIContext<InputAction>& ctx, Entity& parent, int baseId,
                      const std::string& readout, bool canDown, bool canUp,
                      const std::string& dbg, Fn onStep) {
        const float readW0 = std::ceil(theme::text_px(readout.c_str(), theme::type::MD)) + 16.0f;
        const float groupW0 = 28.0f * 2 + readW0 + 4.0f;
        const bool beside = pendingRowLine_ != nullptr && pendingRowParent_ == &parent &&
                            pendingTitleEnd_ + FormMetrics::controlGap + groupW0 <= content_w();
        Entity& host = beside ? *pendingRowLine_ : parent;
        auto row = div(ctx, mk(host, beside ? 3 : baseId),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(beside ? groupW0 : content_w()), pixels(beside ? pendingRowH_ : 36.0f)})
                .with_margin(Margin{.left = pixels(beside ? content_w() - pendingTitleEnd_ - groupW0 : 0.0f)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_row"));
        pendingRowLine_ = nullptr;
        anchor_control(row.ent());
        constexpr float kBtnW = 28.0f;
        constexpr float kH = 24.0f;
        constexpr float kGroupPad = 2.0f;
        const float readW = readW0;
        auto group = div(ctx, mk(row.ent(), 90),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kBtnW * 2.0f + readW + kGroupPad * 2.0f), pixels(kH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(kGroupPad), .left = pixels(kGroupPad)})
                .with_custom_background(theme::over_opacity(theme::Color{0,0,0,255}, card_color(), theme::opacity::kSegmentTrackBlack))
                .with_corner_radius(7.0f)
                .with_debug_name(dbg + "_group"));
        const auto step_button = [&](int id, const char* glyph, bool enabled, const std::string& name) {
            auto btn = button(ctx, mk(group.ent(), id),
                ComponentConfig{}
                    .with_label(glyph)
                    .with_size(ComponentSize{pixels(kBtnW), pixels(kH)})
                    .with_custom_background(theme::over_opacity(theme::Color{0,0,0,255}, card_color(), theme::opacity::kSegmentTrackBlack))
                    .with_custom_hover_bg(enabled ? theme::button_hover_on(theme::over_opacity(theme::Color{0,0,0,255}, card_color(), theme::opacity::kSegmentTrackBlack)) : theme::over_opacity(theme::Color{0,0,0,255}, card_color(), theme::opacity::kSegmentTrackBlack))
                    .with_custom_text_color(enabled ? theme::text_primary() : theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_disabled(!enabled)
                    .with_corner_radius(5.0f)
                    .with_debug_name(name));
            return enabled && btn;
        };
        if (step_button(1, "-", canDown, dbg + "_down")) onStep(-1);
        div(ctx, mk(group.ent(), 2),
            ComponentConfig{}
                .with_label(readout)
                .with_size(ComponentSize{pixels(readW), pixels(kH)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_value"));
        if (step_button(3, "+", canUp, dbg + "_up")) onStep(1);
        if (rowActivate_ && canUp) onStep(1);
    }

    void render_quiet_hours_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 132, "Quiet hours", "settings_quiet_label");
        const int start = Settings::get().get_quiet_start_minutes();
        const int end = Settings::get().get_quiet_end_minutes();
        int selIdx = 0;
        for (size_t i = 0; i < kQuietPresets.size(); ++i)
            if (kQuietPresets[i].start == start && kQuietPresets[i].end == end)
                selIdx = static_cast<int>(i);
        real_segmented(ctx, parent, 133,
                       {kQuietPresets[0].label, kQuietPresets[1].label,
                        kQuietPresets[2].label, kQuietPresets[3].label},
                       selIdx, "settings_quiet", [](int i) {
                           Settings::get().set_quiet_window(
                               kQuietPresets[static_cast<size_t>(i)].start,
                               kQuietPresets[static_cast<size_t>(i)].end);
                       });
    }

    void render_account_row(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app) {
        row_name(ctx, parent, 30, "Auth identity", "settings_identity");
        std::string line;
        if (app.settingsState == ecs::LoadState::Loading) line = "Checking\xe2\x80\xa6";
        else if (app.settingsState == ecs::LoadState::Error) line = "Couldn't reach the server";
        else if (app.settings.ok)
            line = app.settings.user_id.empty() ? "No identity" : app.settings.user_id;
        else line = "Not available on this server";
        readout_line(ctx, parent, 31, line, "settings_account_value");
        if (!app.backend_label.empty())
            readout_line(ctx, parent, 32,
                         app.backend_label + "  \xc2\xb7  " +
                             (app.catalogFeed && app.catalogFeed->live.load()
                                  ? "catalog live" : "catalog not live"),
                         "settings_connection_live", false);
    }

    static void apply_theme(AppComponent& app, const std::string& value) {
        app.themeChoice = value;
        // "System" now tracks the real macOS appearance (macos_is_dark_mode,
        // AppleInterfaceStyle) instead of always falling back to Dark — gap #16
        // resolved. Light/Dark are explicit; System resolves live.
        const theme::Look look = theme::look_for_choice(value, hanabi::os_is_dark_mode());
        auto& s = Settings::get();
        // Persist the CHOICE (light/dark/system) so System stays System across
        // relaunch and re-resolves against the OS each launch.
        // The setter asks for the coalesced save. Writing here too put
        // the whole file back inside the click that picked the theme.
        s.set_theme(value);
        theme::set_look(look);
        // Picking a theme by hand buys a WHOLE interval of it, rather than
        // however many seconds were left on the rotation clock.
        theme_rotation::restart();
    }

    // ── Custom colours (the theme editor) ───────────────────────────────────
    // Two NAMED tokens are editable — the accent family and the find highlight
    // — each as a row of named swatches. What this is not is the colour-picker
    // modal the breakdown sketched: afterhours has no colour-picker widget and
    // no way to raise the macOS one, and a hex field would let one RGB apply to
    // both palettes, which is how the light theme shipped muddy the first time.
    // Each swatch instead carries its own dark and light colour (theme.h).
    // The row name carries the chosen swatch, because the swatch row itself
    // says which one is live only in colour — unreadable at a glance next to a
    // full sheet of blue segments, and invisible to a test.
    void render_accent_row(UIContext<InputAction>& ctx, Entity& parent,
                           AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 160, "Accent", "settings_accent_label");
        swatch_discs(ctx, parent, 161, "settings_accent", theme::accent_choice(),
                     theme::kAccentSwatches, std::size(theme::kAccentSwatches),
                     theme::accent(), [](const std::string& k) { apply_accent(k); });
    }

    void render_highlight_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 162, "Find highlight", "settings_highlight_label");
        swatch_discs(ctx, parent, 163, "settings_highlight", theme::highlight_choice(),
                     theme::kHighlightSwatches, std::size(theme::kHighlightSwatches),
                     theme::find_match(), [](const std::string& k) { apply_highlight(k); });
    }

    // Colour discs at the trailing edge, each disc its own colour with
    // a ring on the chosen one. The chosen name rides beside them, so
    // colour is never the only carrier.
    template <typename Apply>
    void swatch_discs(UIContext<InputAction>& ctx, Entity& parent, int baseId,
                      const std::string& dbg, const std::string& current,
                      const theme::Swatch* list, size_t n,
                      theme::Color defaultColour, Apply apply) {
        struct Entry { std::string key, label; theme::Color colour; };
        std::vector<Entry> entries{{theme::kDefaultChoice, "Default", defaultColour}};
        for (size_t i = 0; i < n; ++i)
            entries.push_back({list[i].key, list[i].label,
                               theme::mode() == theme::Mode::Light ? list[i].light
                                                                   : list[i].dark});
        int cur = 0;
        for (size_t i = 0; i < entries.size(); ++i)
            if (entries[i].key == current) cur = static_cast<int>(i);
        const std::string chosen = entries[static_cast<size_t>(cur)].label;
        const float nameW = std::ceil(theme::text_px(chosen.c_str(), theme::type::MD)) + 12.0f;
        const float discsW = static_cast<float>(entries.size()) * 28.0f;
        const float total = nameW + 8.0f + discsW;
        const bool beside = pendingRowLine_ != nullptr && pendingRowParent_ == &parent &&
                            pendingTitleEnd_ + FormMetrics::controlGap + total <= content_w();
        Entity& host = beside ? *pendingRowLine_ : parent;
        auto row = div(ctx, mk(host, beside ? 3 : baseId),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(beside ? total : content_w()),
                                         pixels(beside ? pendingRowH_ : 36.0f)})
                .with_margin(Margin{.left = pixels(beside ? content_w() - pendingTitleEnd_ - total : 0.0f)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_row"));
        pendingRowLine_ = nullptr;
        anchor_control(row.ent());
        div(ctx, mk(row.ent(), 90),
            ComponentConfig{}
                .with_label(chosen)
                .with_size(ComponentSize{pixels(nameW), pixels(20)})
                .with_margin(Margin{.right = pixels(8)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::MD)
                .with_alignment(TextAlignment::Right)
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_chosen"));
        for (size_t i = 0; i < entries.size(); ++i) {
            const Entry e = entries[i];
            const bool sel = static_cast<int>(i) == cur;
            auto btn = button(ctx, mk(row.ent(), static_cast<int>(i) + 1),
                ComponentConfig{}

                    .with_size(ComponentSize{pixels(28), pixels(28)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::Color{0,0,0,0})
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_on_draw_fg([e, sel](RectangleType rc) {
                        const float u = hanabi::viewport::px(1.0f);
                        const float cx = rc.x + rc.width * 0.5f;
                        const float cy = rc.y + rc.height * 0.5f;
                        if (sel)
                            afterhours::draw_circle(static_cast<int>(cx), static_cast<int>(cy),
                                                    12.0f * u, theme::text_primary());
                        theme::Color c = e.colour; c.a = 255;
                        afterhours::draw_circle(static_cast<int>(cx), static_cast<int>(cy),
                                                (sel ? 9.5f : 10.0f) * u, c);
                    })
                    .with_roundness(0.0f)
                    .with_debug_name(dbg + "_" + e.key));
            hanabi::a11y::set_name(btn.ent(), e.label + (sel ? ", selected" : ""));
            if (btn) apply(e.key);
        }
        if (const int stepped = activated_index(cur, static_cast<int>(entries.size()));
            stepped >= 0)
            apply(entries[static_cast<size_t>(stepped)].key);
    }

    // Apply + persist a colour choice. theme::set_*_choice re-layers the token
    // over the ACTIVE palette immediately, so the sheet retints this frame.
    static void apply_accent(const std::string& key) {
        theme::set_accent_choice(key);
        Settings::get().set_accent_choice(key);  // auto-persists
    }
    static void apply_highlight(const std::string& key) {
        theme::set_highlight_choice(key);
        Settings::get().set_highlight_choice(key);  // auto-persists
    }

    static float pw_title() { return 300.0f; }

    void render_new_line_row(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 152, "New line", "settings_new_line");
        const bool cmdReturn =
            Settings::get().get_send_key() == hanabi::kSendKeyCmdReturn;
        readout_line(ctx, parent, 153, cmdReturn ? "Return" : "Shift+Return or Option+Return",
                     "settings_new_line_value");
    }

    // The login item macOS actually holds. There's no Settings key
    // behind this switch any more than there's one in the reference:
    // a stored yes would go on saying yes after the reader removed the
    // item in System Settings.
    void render_open_at_login_row(UIContext<InputAction>& ctx, Entity& parent,
                                  AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 910, "Open Hanabi at login",
                 "settings_open_at_login");
        const int status = native_login_item_status();
        real_switch(ctx, parent, 912, status == 2, "settings_open_at_login",
                    [](bool v) { native_login_item_set(v); });
        if (status == 3 &&
            action_button(ctx, parent, 914, "Open Login Items Settings",
                          "settings_open_at_login_settings"))
            native_open_login_items_settings();
    }

    void render_restore_tabs_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 154, "Restore open tabs on restart",
                 "settings_restore_tabs");
        const bool on = Settings::get().get_restore_tabs();
        real_switch(ctx, parent, 155, on, "settings_restore_tabs",
                    [](bool v) { Settings::get().set_restore_tabs(v); });
    }

    void render_confirm_quit_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 198, "Quit with Cmd+Q", "settings_confirm_quit");
        using Mode = hanabi::quit_confirmation::Mode;
        const Mode mode = Settings::get().get_quit_mode();
        real_segmented(ctx, parent, 199, {"Ask", "Direct", "Hold", "Press twice"},
                       mode == Mode::Ask ? 0 : mode == Mode::Direct ? 1
                                           : mode == Mode::Hold ? 2 : 3,
                       "settings_quit_mode",
                       [](int idx) {
                           Settings::get().set_quit_mode(
                               idx == 0 ? Mode::Ask : idx == 1 ? Mode::Direct
                                                  : idx == 2 ? Mode::Hold
                                                             : Mode::DoublePress);
                       },
                       {"ask", "direct", "hold", "double"});
    }

    // Diff links: the browser by default; on, the app's Companion.
    void render_escape_stops_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 770, "Escape stops the running turn",
                 "settings_escape_stops_label");
        const bool on = Settings::get().get_escape_stops();
        real_switch(ctx, parent, 771, on, "settings_escape_stops",
                    [](bool v) { Settings::get().set_escape_stops(v); });
    }

    void render_inbox_triage_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app) {
        (void)app;
        int on = 0;
        for (const auto& d : hanabi::triage::kDefinitions)
            if (Settings::get().get_triage_enabled(std::string(d.key))) ++on;
        row_name_with(ctx, parent, 776, "Inbox triage keys",
                      on ? "   \xc2\xb7   " + std::to_string(on) + " of 12 on"
                         : std::string("   \xc2\xb7   all off"),
                      "settings_inbox_triage_label");
    }

    void render_native_diffs_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 760, "Open diffs in Hanabi", "settings_native_diffs");
        // Unchosen reads on, because that's where a diff goes now. Touching
        // the switch is what makes it a stored choice.
        const bool on = Settings::get().get_native_diffs_choice().value_or(true);
        real_switch(ctx, parent, 761, on, "settings_native_diffs",
                    [](bool v) { Settings::get().set_native_diffs(v); });
    }

    void render_open_items_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 762, "Open items in", "settings_open_items");
        const std::string& where = Settings::get().get_open_items_in();
        real_segmented(ctx, parent, 763, {"Split pane", "Overlay", "Browser"},
                       where == "overlay" ? 1 : where == "browser" ? 2 : 0,
                       "settings_open_items", [](int i) {
                           Settings::get().set_open_items_in(i == 1 ? "overlay"
                                                             : i == 2 ? "browser"
                                                                      : "split");
                       });
    }

    void render_jump_latest_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 156, "Jump to the latest message when you return",
                 "settings_jump_latest");
        const bool on = Settings::get().get_jump_to_latest();
        real_switch(ctx, parent, 157, on, "settings_jump_latest",
                    [](bool v) { Settings::get().set_jump_to_latest(v); });
    }

    void render_minimap_row(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 158, "Chat minimap", "settings_minimap");
        const bool on = Settings::get().get_show_minimap();
        real_switch(ctx, parent, 159, on, "settings_minimap",
                    [](bool v) { Settings::get().set_show_minimap(v); });
    }

    // Why macOS is blocking notifications, at the top of the pane that
    // promises them. Never-asked, refused and a checkout build that cannot
    // hold a grant are three different problems with three different fixes,
    // and only one of them is in System Settings.
    void render_notification_blocking(UIContext<InputAction>& ctx, Entity& parent,
                                      float inner) {
        const int state = native_permission_notifications();
        if (state == 1 || state == 3) return;
        const char* words =
            state == 2   ? "Notifications are off in macOS. The chime still works."
            : state == 3 ? "macOS hasn't been asked about notifications yet. The "
                           "first banner this app tries to post is what asks."
            : state == 4 ? "This build can't receive notifications. The chime still works."
                         : "Couldn't check notification permission.";
        auto card = div(ctx, mk(parent, 4),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(inner), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.right = pixels(10), .left = pixels(10)})
                .with_margin(Margin{.top = pixels(20)})
                .with_custom_background(card_color())
                .with_corner_radius(FormMetrics::cardRadius)
                .with_debug_name("settings_notification_blocking"));
        const float held = active_col_w_;
        active_col_w_ = inner - 20.0f;
        formRuled_ = false;
        help_line(ctx, card.ent(), 1, words, "settings_notification_blocking_words");
        if (state == 2 &&
            action_button(ctx, card.ent(), 2, "Open System Settings",
                          "settings_notification_blocking_open"))
            native_open_notifications_settings();
        active_col_w_ = held;
    }

    // One press off, one press back. Undo appears only while the snapshot
    // still stands, because a hand-edited pane isn't Quiet and there is no
    // honest set to undo into.
    void render_quiet_preset_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app);

    void render_notify_show_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 134, "Show notifications",
                 "settings_notify_show");
        const bool on = Settings::get().get_notifications_enabled();
        real_switch(ctx, parent, 135, on, "settings_notify_show",
                    [](bool v) { Settings::get().set_notifications_enabled(v); });
    }

    void render_run_chime_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 174, "Chime when a run finishes",
                 "settings_run_chime");
        const bool on = Settings::get().get_run_chime();
        real_switch(ctx, parent, 175, on, "settings_run_chime",
                    [](bool v) { Settings::get().set_run_chime(v); });
    }

    void render_notify_subagents_row(UIContext<InputAction>& ctx,
                                     Entity& parent, AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 176, "Notify me about sub-agents",
                 "settings_notify_subagents");
        const bool on = Settings::get().get_notify_subagents();
        real_switch(ctx, parent, 177, on, "settings_notify_subagents",
                    [](bool v) { Settings::get().set_notify_subagents(v); });
    }

    // Element ids for the row being drawn, from its place in the
    // catalog. Hand-picked slots collide the moment two changes add a
    // switch to the same card -- both take the next free number they can
    // see -- and the second row then reuses the first row's elements.
    // A catalog place can't be claimed twice. The range sits clear of
    // the ids the older rows still spell out.
    int row_element_id(int at = 0) const {
        return 100000 + rowCatalogAt_ * 8 + at;
    }

    void render_notify_kind_row(UIContext<InputAction>& ctx, Entity& parent,
                                const char* title, const char* dbg, bool on,
                                void (*set)(bool)) {
        row_name(ctx, parent, row_element_id(), title, dbg);
        real_switch(ctx, parent, row_element_id(1), on, dbg, set);
    }

    void render_usage_data_row(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 178, "Send settings to your account",
                 "settings_usage_data");
        const bool on = Settings::get().get_send_usage_data();
        real_switch(ctx, parent, 179, on, "settings_usage_data",
                    [](bool v) { Settings::get().set_send_usage_data(v); });
    }

    // The named palettes, each drawing its own colour beside its name. A row
    // of words all in the same ink is a row a reader has to try one at a time;
    // the point of naming a palette is that it can be recognised.
    void render_palette_row(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app);

    void render_background_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app);

    void render_background_dim_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app) {
        (void)app;
        namespace bg = hanabi::background;
        row_name(ctx, parent, 306, "Background strength", "settings_background_dim");
        const int sel = static_cast<int>(bg::dim_from_key(Settings::get().get_background_dim()));
        real_segmented(ctx, parent, 307, {bg::kDimLabels[0], bg::kDimLabels[1], bg::kDimLabels[2]}, sel,
                       "settings_background_dim",
                       [](int i) { Settings::get().set_background_dim(bg::kDimKeys[i]); });
    }

    static std::string current_palette(const AppComponent& app) {
        if (app.themeChoice == "system") return "System";
        const auto* p = hanabi::theme_presets::find(app.themeChoice);
        return p != nullptr ? p->label
                            : theme::mode() == theme::Mode::Light ? "Day" : "Night";
    }

    // One side's size in points, 10-24 in 1pt steps. The stepper reads the
    // stored scale as its nearest point size, so a reader coming from
    // Smaller or Larger sees 12 or 15 and their prose doesn't move until
    // they step it.
    void render_side_size_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app, bool user) {
        (void)app;
        const std::string dbg =
            user ? "settings_user_text_size" : "settings_assistant_text_size";
        row_name(ctx, parent, user ? 772 : 774,
                 user ? "Your messages size" : "Replies size", dbg);
        const int points = Settings::get().get_side_text_points(user);
        real_stepper(ctx, parent, user ? 773 : 775,
                     std::to_string(points) + "pt",
                     points > static_cast<int>(theme::type_scale::kSideMinPoints),
                     points < static_cast<int>(theme::type_scale::kSideMaxPoints), dbg,
                     [user](int dir) {
                         auto& s = Settings::get();
                         s.set_side_text_points(user, s.get_side_text_points(user) + dir);
                     });
    }

    void render_user_font_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app) {
        (void)app;
        render_side_font_row(ctx, parent, 192, "Your messages",
                             "settings_user_font",
                             Settings::get().get_user_font(),
                             [](const std::string& k) {
                                 Settings::get().set_user_font(k);
                                 queue_font_apply();
                             });
    }

    void render_assistant_font_row(UIContext<InputAction>& ctx, Entity& parent,
                                   AppComponent& app) {
        (void)app;
        render_side_font_row(ctx, parent, 194, "Replies",
                             "settings_assistant_font",
                             Settings::get().get_assistant_font(),
                             [](const std::string& k) {
                                 Settings::get().set_assistant_font(k);
                                 queue_font_apply();
                             });
    }

    // One side's message typeface: the app families, then this Mac's serif,
    // rounded and monospaced designs. "App font" is the absence of a choice,
    // not a family of its own, so a reader who never touches this keeps
    // whatever the app font becomes. A stored family this Mac doesn't have
    // selects "App font" too, because that's what will actually draw.
    template <typename Apply>
    void render_side_font_row(UIContext<InputAction>& ctx, Entity& parent,
                              int id, const std::string& title,
                              const std::string& dbg,
                              const std::string& current, Apply apply) {
        row_name(ctx, parent, id, title, dbg);
        std::vector<std::string> labels{"App font"};
        std::vector<std::string> keys{std::string{}};
        std::vector<std::string> suffixes{"0"};
        int sel = 0;
        for (const auto& choice : hanabi::fonts::side_families()) {
            if (choice.key == current) sel = static_cast<int>(keys.size());
            labels.push_back(choice.label);
            keys.push_back(choice.key);
            // The app families keep the positional names they always had;
            // a design is named for itself, because how many of them a Mac
            // loaded shouldn't change what a script clicks.
            suffixes.push_back(keys.size() <= hanabi::fonts::families().size() + 1
                                   ? std::to_string(keys.size() - 1)
                                   : choice.key);
        }
        real_segmented(ctx, parent, id + 1, labels, sel, dbg,
                       [keys, apply](int i) {
                           apply(keys[static_cast<size_t>(i)]);
                       },
                       suffixes);
    }

    // A side's body weight. It names the face prose draws in, so light
    // belongs here even though it isn't an emphasis; headings and bold runs
    // keep their own weights, and a family without the chosen weight falls
    // down the loader's ladder rather than the row hiding the choice.
    void render_side_weight_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, bool user) {
        (void)app;
        const std::string dbg =
            user ? "settings_user_font_weight" : "settings_assistant_font_weight";
        row_name(ctx, parent, user ? 786 : 788,
                 user ? "Your messages weight" : "Replies weight", dbg);
        std::vector<std::string> labels, keys;
        int sel = 0;
        for (const auto& choice : hanabi::fonts::side_weights()) {
            if (choice.key == Settings::get().get_side_font_weight(user))
                sel = static_cast<int>(keys.size());
            labels.push_back(choice.label);
            keys.push_back(choice.key);
        }
        real_segmented(ctx, parent, user ? 787 : 789, labels, sel, dbg,
                       [keys, user](int i) {
                           Settings::get().set_side_font_weight(
                               user, keys[static_cast<size_t>(i)]);
                           queue_font_apply();
                       },
                       keys);
    }

    // Code, from the families this Mac really loaded. There's no code viewer
    // to match here, so an unset choice selects JetBrains Mono itself: the
    // installed copy with its weights, or the bundled regular where that's
    // all the machine has. A separate bundled segment would name the same
    // effective face twice.
    void render_code_font_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 790, "Code font", "settings_code_font");
        std::vector<std::string> labels;
        std::vector<std::string> keys;
        std::vector<std::string> suffixes;
        const std::string chosen = hanabi::fonts::effective_code_family(
            Settings::get().get_code_font());
        int sel = 0;
        for (const auto& choice : hanabi::fonts::code_families()) {
            if (choice.key == chosen)
                sel = static_cast<int>(keys.size());
            labels.push_back(choice.label);
            keys.push_back(choice.key);
            suffixes.push_back(choice.key);
        }
        real_segmented(ctx, parent, 791, labels, sel, "settings_code_font",
                       [keys](int i) {
                           Settings::get().set_code_font(keys[static_cast<size_t>(i)]);
                           queue_font_apply();
                       },
                       suffixes);
    }

    // The code size as the reference states it: 13 is the ratio, so this
    // number scales every code request rather than being one. The readout
    // shows the resolved value, which is 13 until a reader steps it.
    void render_code_size_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 792, "Code size", "settings_code_font_size");
        const int points =
            hanabi::fonts::resolve_code_points(Settings::get().get_code_font_size());
        real_stepper(ctx, parent, 793, std::to_string(points) + "pt",
                     points > static_cast<int>(theme::type_scale::kCodeExplicitMin),
                     points < static_cast<int>(theme::type_scale::kCodeExplicitMax),
                     "settings_code_font_size", [](int dir) {
                         auto& s = Settings::get();
                         s.set_code_font_size(
                             hanabi::fonts::resolve_code_points(s.get_code_font_size()) +
                             dir);
                         queue_font_apply();
                     });
    }

    // Which mark kinds the rail draws. Each is its own switch because hiding
    // "everything except asks" is the request; a single on/off is the setting
    // one row above this one.
    void render_minimap_marks_row(UIContext<InputAction>& ctx, Entity& parent,
                                  AppComponent& app);

    // ── Rows the registry gained with its panes ──────────────────────────
    //
    // Each of these reads or moves something real. Where the reference has
    // a control Hanabi cannot honour, the pane carries a gap note instead,
    // because a switch that persists a value nothing obeys is worse than
    // its absence.

    void readout_line(UIContext<InputAction>& ctx, Entity& parent, int id,
                      const std::string& text, const std::string& dbg, bool anchor = true) {
        if (text.empty()) return;
        const float px = theme::type::MD;
        const float tw = std::ceil(theme::text_px(text.c_str(), px)) + 12.0f;
        if (pendingRowLine_ != nullptr && pendingRowParent_ == &parent &&
            pendingTitleEnd_ + FormMetrics::controlGap + tw <= content_w()) {
            Entity& host = *pendingRowLine_; pendingRowLine_ = nullptr;
            auto line = div(ctx, mk(host, 3), ComponentConfig{}
                    .with_label(text).with_size(ComponentSize{pixels(tw), pixels(pendingRowH_)})
                    .with_margin(Margin{.left = pixels(content_w() - pendingTitleEnd_ - tw)})
                    .with_align_items(AlignItems::Center).with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary()).with_font_size(px)
                    .with_alignment(TextAlignment::Right).with_roundness(0.0f).with_debug_name(dbg));
            if (anchor) anchor_control(line.ent());
            return;
        }
        pendingRowLine_ = nullptr;
        const auto lines = wrap_form_text(text, px, content_w() - 12.0f);
        auto block = div(ctx, mk(parent, id), ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()),
                                         pixels(std::max(28.0f, 15.0f * static_cast<float>(lines.size()) + 10.0f))})
                .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
                .with_justify_content(JustifyContent::Center)
                .with_transparent_bg().with_roundness(0.0f).with_debug_name(dbg));
        int k = 0;
        for (const auto& ln : lines) { ++k;
            div(ctx, mk(block.ent(), k), ComponentConfig{}
                    .with_label(ln).with_size(ComponentSize{pixels(content_w()), pixels(15)})
                    .with_transparent_bg().with_custom_text_color(theme::text_secondary())
                    .with_font_size(px).with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f).with_debug_name(dbg + "_" + std::to_string(k))); }
        if (anchor) anchor_control(block.ent());
    }

    bool action_button(UIContext<InputAction>& ctx, Entity& parent, int id,
                       const std::string& label, const std::string& dbg, bool enabled = true) {
        const float w = std::min(content_w(),
            std::ceil(theme::text_px(label.c_str(), theme::type::DESIGN_BUTTON,
                                     afterhours::colors::FontWeight::Medium)) + 24.0f);
        const bool beside = pendingRowLine_ != nullptr && pendingRowParent_ == &parent &&
                            !pendingStack_ && pendingTitleEnd_ + FormMetrics::controlGap + w <= content_w();
        Entity& host = beside ? *pendingRowLine_ : parent;
        auto row = div(ctx, mk(host, beside ? 3 : id), ComponentConfig{}
                .with_size(ComponentSize{pixels(beside ? w : content_w()),
                                         pixels(beside ? pendingRowH_ : 36.0f)})
                .with_margin(Margin{.left = pixels(beside ? content_w() - pendingTitleEnd_ - w : 0.0f)})
                .with_flex_direction(FlexDirection::Row).with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center).with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg().with_roundness(0.0f).with_debug_name(dbg + "_row"));
        pendingRowLine_ = nullptr;
        auto btn = button(ctx, mk(row.ent(), 1), ComponentConfig{}
                .with_label(label).with_size(ComponentSize{pixels(w), pixels(24)})
                .with_custom_background(theme::over_opacity(theme::text_primary(), card_color(), 0.08))
                .with_custom_hover_bg(theme::button_hover_on(card_color()))
                .with_custom_text_color(enabled ? theme::text_primary() : theme::text_faint())
                .with_font_size(theme::type::DESIGN_BUTTON)
                .with_font_weight(afterhours::colors::FontWeight::Medium)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center).with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press).with_disabled(!enabled)
                .with_text_overflow(TextOverflow::Ellipsis).with_corner_radius(6.0f)
                .with_debug_name(dbg));
        anchor_control(btn.ent());
        return enabled && (static_cast<bool>(btn) || rowActivate_);
    }


    void render_hide_matching_row(UIContext<InputAction>& ctx, Entity& parent,
                                  AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 880, "Hide sessions matching",
                 "settings_hide_matching_label");
        pendingRowLine_ = nullptr;
        // The draft lives here so typing an invalid pattern doesn't
        // fight the store; every edit still writes through, because
        // an invalid pattern hides nothing.
        static std::string draft;
        draft = Settings::get().get_hide_sessions_matching();
        auto chrome = hanabi::surface::field(content_w(), 11, 28.0f);
        chrome.with_corner_radius(6.0f).with_margin(Margin{.bottom = pixels(8)});
        auto field = hanabi::ui::edged_text_input(
            ctx, mk(parent, 881), draft, chrome, "settings_hide_matching",
            theme::type::MD);
        hanabi::a11y::set_name(field.ent(), "Hide sessions matching");
        anchor_control(field.ent());
        if (draft != Settings::get().get_hide_sessions_matching())
            Settings::get().set_hide_sessions_matching(draft);
        bool valid = true;
        if (!draft.empty()) {
            try { (void)std::regex(draft); }
            catch (const std::regex_error&) { valid = false; }
        }
        help_line(ctx, parent, 882,
                  valid ? "Regex matched against titles, across sidebar, inbox, tabs and search."
                        : "Not a valid regex. Nothing is hidden.",
                  "settings_hide_matching_help");
    }

    void render_search_index_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app) {
        row_name(ctx, parent, 885, "Searchable in memory",
                 "settings_search_index_label");
        const auto& index = app.searchIndex.index;
        readout_line(ctx, parent, 886,
                     std::to_string(index.content_docs()) + " conversations  \xc2\xb7  " +
                         human_bytes(index.accounted_bytes()),
                     "settings_search_index_value", false);
        if (index.at_ceiling())
            help_line(ctx, parent, 887,
                      "Index full: oldest conversations are not searchable.",
                      "settings_search_index_full");
        if (index.truncated_docs() > 0)
            help_line(ctx, parent, 888,
                      std::to_string(index.truncated_docs()) +
                          " long conversation(s) are only partly searchable.",
                      "settings_search_index_truncated");
        const std::string coverage = app.searchIndex.coverage_line(app.catalog_size());
        if (!coverage.empty())
            help_line(ctx, parent, 889, coverage, "settings_search_index_coverage");
    }

    void render_message_index_size_row(UIContext<InputAction>& ctx,
                                       Entity& parent, AppComponent& app) {
        namespace limits = hanabi::message_index_limits;
        row_name(ctx, parent, 890, "Maximum index size",
                 "settings_message_index_size_label");
        const std::uint64_t current = Settings::get().get_message_index_bytes();
        std::vector<std::string> labels;
        int selected = 0;
        for (std::size_t i = 0; i < limits::kChoices.size(); ++i) {
            labels.push_back(std::to_string(limits::kChoices[i] >> 20) + " MB");
            if (limits::kChoices[i] == current) selected = static_cast<int>(i);
        }
        real_segmented(ctx, parent, 891, labels, selected,
                       "settings_message_index_size", [&app](int i) {
                           Settings::get().set_message_index_bytes(
                               hanabi::message_index_limits::kChoices[
                                   static_cast<std::size_t>(i)]);
                           // The row above this one should answer the
                           // click, not the next search drive.
                           app.sync_message_index_limit();
                       });
        help_line(ctx, parent, 892,
                  "Open and recent conversations keep the room.",
                  "settings_message_index_size_help");
    }


    void render_ring_strength_row(UIContext<InputAction>& ctx, Entity& parent,
                                  AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 895, "Ring strength", "settings_pane_ring_strength");
        const int v = Settings::get().get_pane_ring_strength();
        real_stepper(ctx, parent, 896, std::to_string(v) + "%", v > 50, v < 150,
                     "settings_pane_ring_strength", [](int dir) {
                         auto& st = Settings::get();
                         st.set_pane_ring_strength(st.get_pane_ring_strength() + dir * 10);
                     });
    }

    void render_cache_count_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, bool threads) {
        (void)app;
        row_name(ctx, parent, threads ? 815 : 817,
                 threads ? "Conversations kept" : "Keep per conversation",
                 threads ? "settings_cache_threads" : "settings_cache_messages");
        const int v = threads ? Settings::get().get_transcript_cache_threads()
                              : Settings::get().get_transcript_cache_messages();
        real_stepper(ctx, parent, threads ? 816 : 818,
                     std::to_string(v) + (threads ? "" : " messages"),
                     v > 1, threads ? v < 20 : v < 500,
                     threads ? "settings_cache_threads" : "settings_cache_messages",
                     [threads](int dir) {
                         auto& st = Settings::get();
                         if (threads)
                             st.set_transcript_cache_threads(
                                 st.get_transcript_cache_threads() + dir);
                         else
                             st.set_transcript_cache_messages(
                                 st.get_transcript_cache_messages() + dir * 10);
                     });
    }

    void render_restore_views_row(UIContext<InputAction>& ctx, Entity& parent,
                                  AppComponent& app);

    void render_memory_usage_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app) {
        row_name(ctx, parent, 810, "Kept in memory", "settings_memory_usage_label");
        readout_line(ctx, parent, 811,
                     std::to_string(app.transcriptCache.size()) + " of " +
                         std::to_string(app.transcriptCache.max_threads()) +
                         " transcripts",
                     "settings_memory_usage_value", false);
        if (action_button(ctx, parent, 813, "Clear chat cache",
                          "settings_clear_chat_cache",
                          !app.transcriptCache.empty()))
            app.clear_transcript_cache();
    }

    // kind: 0 notifications, 1 Screen Recording, 2 Accessibility. The two
    // capture grants also carry the helper's door, because a status and a
    // bare trip to System Settings is what the helper exists to replace.
    void render_permission_row(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app, int kind) {
        const int base = row_element_id();
        const char* name = kind == 0 ? "Notifications"
                           : kind == 1 ? "Screen Recording" : "Accessibility";
        const std::string key = kind == 0 ? "notifications" : kind == 1 ? "screen" : "accessibility";
        row_name(ctx, parent, base, name, "settings_perm_" + key + "_label");
        const int state = kind == 0   ? native_permission_notifications()
                          : kind == 1 ? native_permission_screen_recording()
                                      : native_permission_accessibility();
        const char* words = state == 1   ? "Allowed"
                            : state == 2 ? "Not allowed"
                            : state == 3 ? "Not asked yet"
                            : state == 4 ? "Unavailable in this build"
                                         : "Unknown";
        readout_line(ctx, parent, base + 1, words,
                     "settings_perm_" + key + "_value", false);
        if (kind == 2 && !Settings::get().get_capture_app_text())
            help_line(ctx, parent, base + 2,
                      "Only used when app text is on for screenshots.",
                      "settings_perm_accessibility_help");
        if (state != 1 && state != 4 &&
            action_button(ctx, parent, base + 3, "Open System Settings",
                          "settings_perm_" + key + "_open")) {
            if (kind == 0) native_open_notifications_settings();
            else if (kind == 1) native_open_screen_recording_settings();
            else native_open_accessibility_settings();
        }
        if (kind == 1 &&
            action_button(ctx, parent, base + 4, "Set up capture\xe2\x80\xa6",
                          "settings_perm_capture_helper"))
            app.captureHelperOpen = true;
    }

    void render_report_bug_row(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app) {
        row_name(ctx, parent, 840, "Report a bug", "settings_report_bug_label");
        help_line(ctx, parent, 841,
                  "Attaches a screenshot of this window.",
                  "settings_report_bug_help");
        if (action_button(ctx, parent, 842, "Report\xe2\x80\xa6",
                          "settings_report_bug"))
            open_bug_report(app, "settings");
    }

    void render_autocompact_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 850, "Compaction boundary",
                 "settings_autocompact_label");
        const int pct = Settings::get().get_account_autocompact();
        readout_line(ctx, parent, 851,
                     pct == 0 ? "Harness default (no preference)"
                              : std::to_string(pct) + "% of the context window",
                     "settings_autocompact_value");
        help_line(ctx, parent, 852,
                  "Set on the web; /autocompact overrides one conversation.",
                  "settings_autocompact_help");
    }

    // The web's own switches, with no toggle: enabled first, support only
    // once a catalog read has actually answered, and one link to where the
    // switch lives. A failed read changes nothing it already knew.
    void render_labs_web_row(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app) {
        row_name(ctx, parent, 860, "Switches the web owns", "settings_labs_web_label");
        const auto& web = hanabi::experiments::web_state();
        int id = 861;
        bool first = true;
        for (const auto* c : hanabi::experiments::web_cases()) {
            std::string line = c->title;
            line += "  \xc2\xb7  ";
            if (web.reading != hanabi::experiments::Reading::Read) {
                line += web.reading == hanabi::experiments::Reading::Failed
                            ? "Server didn't answer"
                            : "Not read yet";
            } else {
                line += web.is_on(c->webSlug) ? "On"
                                              : "Off";
                if (const auto ok = web.supported(c->webSlug))
                    line += *ok ? ""
                                : "  \xc2\xb7  Not offered to your account";
                if (c->availability != hanabi::experiments::Availability::Live)
                    line += "  \xc2\xb7  Not in Hanabi yet";
            }
            readout_line(ctx, parent, id++, line,
                         std::string("settings_labs_web_") + c->key, first);
            first = false;
        }
        if (!app.webBaseUrl.empty() &&
            action_button(ctx, parent, id, "Change on web", "settings_labs_web_open")) {
            std::string base = app.webBaseUrl;
            while (!base.empty() && base.back() == '/') base.pop_back();
            hanabi::links::open(base + api::web_experiments::kExperimentsSettingsPath);
        }
    }

    void render_debug_build_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app) {
        row_name(ctx, parent, 870, "This build", "settings_debug_build_label");
        readout_line(ctx, parent, 871,
                     std::string("Hanabi ") + hanabi::kVersion + "  \xc2\xb7  " +
                         hanabi::build_stamp(),
                     "settings_debug_build_value");
        readout_line(ctx, parent, 872,
                     app.backend_label.empty()
                         ? "Fixtures (offline mock)"
                         : "Endpoint: " + app.backend_label,
                     "settings_debug_backend_value", false);
        readout_line(ctx, parent, 873,
                     std::getenv("HANABI_PROF") != nullptr
                         ? "Profiling: on for this launch"
                         : "Profiling: off (HANABI_PROF=1 at launch turns it on)",
                     "settings_debug_prof_value", false);
    }

    // Every gate, kept ones included, with what is stored beside what the
    // app obeys. The two differ exactly where a reader would otherwise be
    // confused: a case with no feature is off whatever is stored.
    void render_debug_gates_row(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 880, "Experiment gates", "settings_debug_gates_label");
        int id = 881;
        bool first = true;
        for (const auto& c : hanabi::experiments::kCases) {
            const auto stored = Settings::get().experiment_choice(c.key);
            std::string line = c.title;
            line += "  \xc2\xb7  ";
            line += hanabi::experiments::availability_label(c.availability);
            line += "  \xc2\xb7  stored ";
            line += stored ? (*stored ? "on" : "off") : "never chose";
            line += "  \xc2\xb7  effective ";
            line += hanabi::experiments::effective(c, stored) ? "on" : "off";
            if (c.defaultOn) line += "  \xc2\xb7  defaults on";
            readout_line(ctx, parent, id++, line,
                         std::string("settings_debug_gate_") + c.key, first);
            first = false;
        }
    }

    void render_version_row(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 890, "Version", "settings_version_label");
        const std::string line = std::string("Hanabi ") + hanabi::kVersion + " (" +
                                 hanabi::build_stamp() + ")";
        readout_line(ctx, parent, 891, line, "settings_version_value", false);
        if (app.updatePending) {
            readout_line(ctx, parent, 894, "An update is ready.",
                         "settings_update_ready", false);
            if (action_button(ctx, parent, 895, "Restart to update",
                              "settings_update_restart")) {
                app.updateRestartRequested = true;
#if !defined(AFTER_HOURS_ENABLE_E2E_TESTING)
                if (hanabi::update_ready::relaunch_after_exit(app.updateWatch.path))
                    afterhours::graphics::request_quit();
#endif
            }
        }
        if (action_button(ctx, parent, 893, "Copy version", "settings_version_copy")) {
            hanabi::clipboard::set_text(line);
            app.raise_toast("Copied", std::string(),
                            AppComponent::ToastUndo::None);
        }
    }

    // Connection > Services and the sheet behind its button
    // (ecs/connect_service.h). They aren't a system of their own for the
    // same reason Space settings isn't: a registered system costs the
    // frame loop traffic whether or not it draws, and Settings already
    // runs every frame to poll the round trip a closed sheet left behind.
    void render_services_row(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app);
    void render_connect_service_sheet(UIContext<InputAction>& ctx,
                                      AppComponent& app);
    void drive_butterfly_work(AppComponent& app);

    void render_endpoint_row(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app) {
        row_name(ctx, parent, 170, "Endpoint", "settings_endpoint");
        const std::string& fileError = !app.backendError.empty()
                                           ? app.backendError
                                           : app.backendSettings.error;
        if (!fileError.empty())
            help_line(ctx, parent, 171, fileError,
                      "settings_endpoint_error");
        std::vector<std::string> ids{api::kMockEndpointId};
        std::vector<std::string> labels{"Mock \xc2\xb7 offline sample data"};
        for (const api::BackendEndpoint& e : app.backendSettings.endpoints) {
            ids.push_back(e.id);
            // The name the reader chose, never the host: Settings is where
            // screenshots come from.
            labels.push_back(e.name + " \xc2\xb7 " + e.type +
                             (e.id == app.backendSettings.default_endpoint &&
                                      app.backendSettings.present
                                  ? " \xc2\xb7 default"
                                  : ""));
        }
        int selected = -1;
        for (int i = 0; i < static_cast<int>(ids.size()); ++i)
            if (ids[static_cast<std::size_t>(i)] == app.backendEndpointId)
                selected = i;
        radio_list(ctx, parent, 172, labels, selected, "settings_endpoint",
                   [&app, ids](int i) {
                       app.requestBackendSwitch =
                           ids[static_cast<std::size_t>(i)];
                   });
        help_line(
            ctx, parent, 173,
            app.backendSettings.present
                ? "Switching closes conversation tabs. Drafts stay with their endpoint."
                : app.backendSettings.endpoints.empty()
                      ? "No .settings.json found. Add one beside the app or at the repo root."
                      : "No .settings.json found. Add one beside the app or at the repo root.",
            "settings_endpoint_note");
    }

    // Widths resolved from this frame's actual panel and active column.
    float active_panel_w_ = kPanelW;
    float active_col_w_ = 0.0f;

    Entity* pendingRowLine_ = nullptr;
    Entity* rowLine_ = nullptr;
    bool pendingStack_ = false;
    Entity* pendingRowParent_ = nullptr;
    float pendingTitleEnd_ = 0.0f;
    float pendingRowH_ = 44.0f;
    bool formRuled_ = false;
    std::string openPicker_;
    std::string editingTemplate_;
    int cardRowAt_ = 0;
    int rowCatalogAt_ = 0;
    std::string archivedQuery_;
    struct ArchivedRow {
        std::string id;
        std::string title;
        std::string group;
        std::int64_t updated = 0;
    };
    std::vector<ArchivedRow> archivedRows_;
    std::string archivedRowsKey_;
    bool rowFocused_ = false;
    bool rowActivate_ = false;
    bool revealRow_ = false;
    std::string rowTitle_;
    cat::Origin rowOrigin_ = cat::Origin::Device;

    bool wasOpen_ = false;
    int searchFocusFrames_ = 0;
    afterhours::EntityID focusAnchor_ = 0;
    // The row the anchor last focused, so a keyboard move to the next row
    // still counts as Settings keeping a caret it already owns.
    afterhours::EntityID lastAnchor_ = 0;
    afterhours::EntityID searchFieldId_ = 0;
    afterhours::EntityID restoreId_ = 0;
    int restoreFrames_ = 0;
    std::string pendingActivate_;

    static constexpr int kRevealFrames = 30;
};

// The sidebar's host call, defined in settings_unit.cpp. It reuses the
// sheet's own row builder, so a pane row looks and behaves the same in both
// places and there is one selection. It can't stay defined here: it's a free
// function, so two units including this header would each define it.
void render_settings_pane_list(UIContext<InputAction>& ctx,
                                      Entity& parent, AppComponent& app,
                                      float width, bool rail, float height);

}  // namespace ecs
