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

#include <afterhours/src/plugins/files.h>

#include "../api/disk_cache.h"
#include "surface_tabs.h"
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
#include "../ui/model_menu.h"
#include "../ui/effort_menu.h"
#include "../ui/slash_commands.h"
#include "../util/scroll_prefs.h"
#include "../ui/accessibility.h"
#include "../ui/control_state.h"
#include "../ui/edged_field.h"
#include "keyboard_focus.h"

namespace ecs {

namespace cat = hanabi::settings_catalog;

// The pane list, drawn into whatever host asks for it. The sheet calls this
// with its own column; the sidebar calls it with the sidebar's, at the width
// the sidebar reserves and over the sidebar's own fill -- the host owns both,
// so the list never paints a background or carries a width of its own.
// The anchor the hosted list wants focused this frame, handed to the sheet's
// own focus pass because the host draws first and the sheet is the one owner.
inline afterhours::EntityID& hosted_focus_anchor() {
    static afterhours::EntityID id = 0;
    return id;
}

// The search FIELD, when the sidebar draws it. The reference puts "Search
// settings" in the sidebar under the shelf, above the pane list -- not in
// the content pane -- so hosted, the sidebar owns the field and the sheet
// only needs its focusable id to keep the caret and to route Down/Enter.
// 0 when the sidebar did not draw one this frame (sheet path, or too
// narrow to host), in which case the sheet draws its own row as before.
inline afterhours::EntityID& hosted_search_field() {
    static afterhours::EntityID id = 0;
    return id;
}

void render_settings_pane_list(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app, float width, bool rail,
                               float height = 0.0f);

struct SettingsSystem : afterhours::System<UIContext<InputAction>> {
    float dt_ = 0.016f;
    void for_each_with(Entity&, UIContext<InputAction>& ctx, float dt) override {
        dt_ = dt;
        hanabi::prof::Scope _sys("system.settings");
        auto* app = find_singleton<AppComponent>();
        if (!app) return;

        drain_reapply(*app);
        // Apply a PENDING font swap at the top of the frame, BEFORE any text is
        // rendered this frame — mutating the FontManager's DEFAULT_FONT handle
        // mid-render (from a click handler) can leave the in-flight render using
        // a stale/half-updated font handle (freeze/crash risk). Deferring the
        // load_font to frame-top makes the swap atomic w.r.t. rendering.
        apply_pending_font();

        if (!app->showSettings) {
            if (wasOpen_) release_focus(ctx, *app);
            wasOpen_ = false;
            if (restoreFrames_ > 0) {
                --restoreFrames_;
                ctx.set_focus(restoreId_);
            }
            return;
        }

        ctx.theme.background = theme::panel_bg();
        ctx.theme.font_muted = theme::text_secondary();

        // Fetch account/settings from the backend ONCE when the overlay opens
        // (so the user can verify setup). The loader services requestSettings on
        // a worker; we only kick it when idle + not already loaded. Read-only.
        if (app->settingsState == ecs::LoadState::Idle && !app->requestSettings)
            app->requestSettings = true;

        // Keep themeChoice in sync with the look the app booted with
        // (main.cpp applies the persisted theme via theme::set_look at startup
        // but doesn't touch themeChoice). Reconcile to the look's own name
        // (light / dark / classic / win95); leave an explicit "system" intact.
        if (app->themeChoice != "system") app->themeChoice = theme::choice_for_look(theme::look());

        if (!wasOpen_) adopt_open_state(ctx, *app);
        else if (!app->settingsRoute.empty()) follow_route(*app);
        wasOpen_ = true;

        if (app->escape == EscapeIntent::CloseSettings) {
            if (!app->settingsQuery.empty()) {
                clear_query(*app);
                return;
            }
            // Escape leaves the SURFACE alone: the reference's Escape in a
            // settings pane clears the query and drops focus, and a tab is
            // not something Escape closes (its × is). Nothing to set here --
            // showSettings is derived from the pane's selected id.
            release_focus(ctx, *app);
            wasOpen_ = false;
            return;
        }

        Entity& uiRoot = ui_imm::getUIRootEntity();
        const float sw = hanabi::viewport::width();
        const float sh = hanabi::viewport::height();

        cat::Pane pane = current_pane(*app);
        const std::vector<const cat::Row*> paneRows = visible_rows(pane);
        const std::vector<cat::Hit> hits = cat::search(app->settingsQuery);
        const bool searching = !cat::normalize_query(app->settingsQuery).empty();

        cat::Stops stops;
        stops.content = static_cast<int>(paneRows.size());
        stops.searching = searching;
        stops.results = static_cast<int>(hits.size());
        apply_keyboard(ctx, *app, stops, hits, paneRows);

        const cat::Focus focus = read_focus(*app, stops);

        // Hosted by a TAB: the pane hands over its content rect and the
        // panel fills it. No scrim, no floating card, no close button of its
        // own -- the tab's × is how it closes, the way every other tab does.
        const bool hostedInTab = app->settingsHostW > 0.0f;
        const bool rail = sw < kRailBelowWindowW;
        const float navW = rail ? kNavRailW : kNavW;
        const float wantedPh = kPadV * 2.0f + kHeaderH + kSearchRowH + kBodyH;
        const RectangleType host = layout_sidebar_rect();
        // Beside the host column, not on top of it -- but never at the cost of
        // the sheet's own margin: on a narrow window the host takes most of the
        // width, and a sheet squeezed into what is left is narrower than the
        // window can afford. Below that point the host gives the space back.
        const float beside = sw - host.width;
        const bool besideFits =
            beside >= kMinSheetW + hanabi::surface::kWindowMargin * 2.0f;
        const float hostW = besideFits ? host.width : 0.0f;
        hanabi::surface::Rect panelRect = hanabi::surface::centered(
            sw - hostW, sh, kPanelW, wantedPh);
        panelRect.x += hostW;
        if (hostedInTab)
            panelRect = hanabi::surface::Rect{app->settingsHostX,
                                              app->settingsHostY,
                                              app->settingsHostW,
                                              app->settingsHostH};
        active_panel_w_ = panelRect.width;
        const float ph = panelRect.height;
        // Hosted in a tab there is no title block and no search row in the
        // pane (the sidebar owns the search), so the body gets that height.
        // Decided by the SAME predicate the sidebar uses to host the pane
        // list (the column beside it fits a sheet), not by whether the
        // sidebar has published a field id yet: on the first frame the
        // order of systems left that id unset, the sheet drew its own row,
        // and a stale twin named "settings_search" lived on in the
        // collection to be found first by every script asking for it.
        const bool sidebarOwnsSearch = hostedInTab && besideFits;
        const float bodyViewH = std::max(
            40.0f, ph - kPadV * 2.0f - (hostedInTab ? 0.0f : kHeaderH) -
                       (sidebarOwnsSearch ? 0.0f : kSearchRowH));
        const float px = panelRect.x;
        const float py = panelRect.y;

        // Dimmed full-window backdrop. The UI fill pipeline has alpha blending
        // disabled (afterhours gap #13), so pre-blend a translucent black over
        // the window background via theme::over to get a real "dim" instead of
        // an opaque black slab.
        // Click-outside-to-close: the backdrop spans the whole window and sits
        // UNDER the panel, but the immediate-mode button reports a click for
        // ANY press while the cursor is over its (full-window) rect — including
        // presses that land on the panel drawn on top of it. That fired the
        // dismiss on every click inside the modal (the reported bug). Fix: only
        // dismiss when the cursor is genuinely OUTSIDE the panel rect. Esc-close
        // still works (handled above); clicks on rows/labels/empty panel space
        // now do nothing.
        // The scrim belongs to a sheet over the window. A tab has no scrim:
        // the pane IS the settings surface, and the sidebar beside it stays
        // live, which is how the reader gets back to a conversation.
        bool backdrop = false;
        if (!hostedInTab)
            backdrop = static_cast<bool>(
                button(ctx, mk(uiRoot, 8000),
                       hanabi::surface::scrim(sw, sh, 10)
                           .with_debug_name("settings_backdrop")));
        if (backdrop) {
            const bool insidePanel = afterhours::ui::is_mouse_inside(
                ctx.mouse.pos, RectangleType{px, py, panelRect.width, ph});
            // The sidebar HOSTS the pane list while this sheet is open, so a
            // press there is navigation, not a reach past the sheet. Treat the
            // host's column as part of the surface: dismissing on a click that
            // was choosing a pane is the same bug the panel-rect check above
            // was added for, one column further left.
            const bool insideHost =
                layout_sidebar_rect().width > 0.0f &&
                afterhours::ui::is_mouse_inside(ctx.mouse.pos,
                                                layout_sidebar_rect());
            // Dead while hosted in a tab (backdrop is false above): a tab
            // has no outside to click. Kept for the sheet path.
            if (!insidePanel && !insideHost) {
                app->showSettings = false;
                release_focus(ctx, *app);
                wasOpen_ = false;
                return;
            }
        }

        auto panelCfg = hanabi::surface::sheet(panelRect, hostedInTab ? 2 : 11)
                .with_debug_name("settings_panel");
        if (hostedInTab)
            // The card under it already drew Settings at 0.88 over the
            // smoke; an opaque sheet here would bury that.
            panelCfg.with_transparent_bg()
                .with_border(theme::Color{0, 0, 0, 0}, pixels(0.0f))
                .with_roundness(0.0f);
        auto panel = div(ctx, mk(uiRoot, 8010), panelCfg);

        render_header(ctx, panel.ent(), *app);
        const float bodyW = std::max(120.0f, panelRect.width - kPadH * 2.0f);
        // Hosted: the sidebar drew the search field this frame (the
        // reference's placement); the sheet keeps only its id. Otherwise
        // the row is the sheet's, as it always was.
        if (sidebarOwnsSearch) {
            if (hosted_search_field() != 0) searchFieldId_ = hosted_search_field();
            hosted_search_field() = 0;
        } else {
            render_search_field(ctx, panel.ent(), *app, navW, bodyW);
        }

        auto body = div(ctx, mk(panel.ent(), 500),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(bodyViewH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_body"));

        const bool hostedElsewhere = hostW > 0.0f;
        (void)besideFits;
        if (searching)
            render_results(ctx, body.ent(), *app, hits, navW, bodyViewH, focus);
        else if (!hostedElsewhere)
            render_nav(ctx, body.ent(), *app, pane, navW, bodyViewH, rail,
                       focus);

        const float listW = (searching || !hostedElsewhere) ? navW : 0.0f;
        render_pane_column(ctx, body.ent(), *app, pane, paneRows,
                           bodyW - listW, bodyViewH, focus, searching);

        if (focusAnchor_ == 0 && hosted_focus_anchor() != 0)
            focusAnchor_ = hosted_focus_anchor();
        hosted_focus_anchor() = 0;
        // A SHEET may hold the keyboard for as long as it is up -- nothing
        // else is reachable behind it. A TAB may not: the other pane's
        // composer is right there, and re-taking the caret every frame made
        // it impossible to type in it while Settings was open in the pane
        // beside it. Hosted in a tab, the grab is spent once (the frames
        // counter the open sets) and then the caret belongs to whoever
        // takes it.
        if (!ctx.mouse.just_pressed) {
            if (focus.zone == cat::Zone::Search) {
                // Hosted in a tab, the grab may KEEP the caret but never
                // TAKE it: re-focusing the field it already owns is what
                // makes keyboard navigation in the results work, while
                // stealing it back from another pane's composer is what
                // made that composer untypable. A sheet still grabs
                // unconditionally -- nothing else is reachable behind it.
                const bool holdsIt = ctx.focus_id == searchFieldId_;
                const bool nobodyHasIt = ctx.focus_id == ctx.ROOT;
                const bool mayGrab = app->settingsHostW <= 0.0f ||
                                     searchFocusFrames_ > 0 || holdsIt ||
                                     nobodyHasIt;
                if (searchFocusFrames_ > 0) --searchFocusFrames_;
                if (mayGrab) ctx.set_focus(searchFieldId_);
            } else if (focusAnchor_ != 0) {
                // The row anchor follows the search field's rule: hosted in
                // a tab it may keep the caret, never take it. It re-focused
                // its row on every frame that wasn't a press, so a click on
                // the other pane's composer lasted one frame whenever a
                // settings row held the anchor. "Keeping" has to include
                // the row the anchor moved FROM and the search field, or
                // Tab and the arrows would stop moving within the panel:
                // those are the focuses Settings itself last owned. A
                // composer (or anything else outside) isn't one of them,
                // so the anchor leaves it alone until the reader clicks
                // back into Settings.
                const bool holdsIt = ctx.focus_id == focusAnchor_ ||
                                     ctx.focus_id == lastAnchor_ ||
                                     ctx.focus_id == searchFieldId_;
                const bool nobodyHasIt = ctx.focus_id == ctx.ROOT;
                if (app->settingsHostW <= 0.0f || holdsIt || nobodyHasIt) {
                    ctx.set_focus(focusAnchor_);
                    lastAnchor_ = focusAnchor_;
                }
            }
        }
        focusAnchor_ = 0;

        if (app->settingsRevealFrames > 0) --app->settingsRevealFrames;
        if (app->settingsRevealFrames == 0) app->settingsRevealRow.clear();
    }

    // ---- layout constants (single source of truth for panel WIDTH + height +
    // the consistent vertical rhythm; Task B). A section = a small gap, a
    // header label, then its control. Between-section gap == kSectionGap;
    // label-> control gap is baked into the label's own bottom via kLabelH.
    // PANEL WIDTH is ONE constant (kPanelW). Every content-width computation
    // (segmented-control gutters etc.) derives from content_w() so they can't
    // drift. Widened from 360 → 600 so the whole section set fits WITHOUT
    // vertical scrolling on a normal window (Task 1).
    static constexpr float kPanelW = 720.0f;    // maximum panel width
    static constexpr float kTwoColumnMinWindowW = 720.0f;
    static constexpr float kNavW = 186.0f;
    static constexpr float kNavRailW = 96.0f;
    static constexpr float kRailBelowWindowW = 720.0f;
    static constexpr float kNavRowH = 28.0f;
    static constexpr float kNavGroupH = 15.0f;
    static constexpr float kNavGutter = 12.0f;
    static constexpr float kSearchRowH = hanabi::surface::kFieldH + 10.0f;
    static constexpr float kBodyH = 470.0f;
    static constexpr float kResultRowH = 40.0f;
    // Below this the sheet cannot sit beside the host and still be read.
    static constexpr float kMinSheetW = 520.0f;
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
    static constexpr float kThemeRowH = 30.0f;   // segmented control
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
    static constexpr float kCacheRowH = 28.0f;   // usage + clear button
    // The export row is two lines, not one: the destination is a PATH now
    // that the user can choose it, and a path plus two buttons does not fit
    // across one 264px column without truncating the path to uselessness.
    static constexpr float kExportRowH = 52.0f;  // destination line + buttons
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
                .with_label(" ")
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
        div(ctx, mk(header.ent(), 2),
            ComponentConfig{}
                .with_label("How the app looks, what it keeps, and where it points")
                .with_size(ComponentSize{percent(1.0f), pixels(kSubtitleH)})
                .with_margin(Margin{.top = pixels(4)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("settings_subtitle"));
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
        return id == "global_chords" || id == "command_chords";
    }

    static bool row_available(std::string_view id) {
        if (row_is_extra(id)) return false;
        if (id == "font_weight") return available_font_weight_count() > 1;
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
                        const std::vector<const cat::Row*>& paneRows) {
        cat::Focus f = read_focus(app, stops);

        const bool shift = ctx.is_held_down(InputAction::WidgetMod);
        if (ctx.pressed(InputAction::WidgetNext)) {
            f = shift ? cat::focus_prev(f, stops) : cat::focus_next(f, stops);
            write_focus(app, f);
            if (f.zone == cat::Zone::Search) searchFocusFrames_ = 2;
            return;
        }

        if (f.zone != cat::Zone::Search) {
            int delta = 0;
            if (hanabi::keys::pressed(hanabi::keys::kDown)) delta = +1;
            if (hanabi::keys::pressed(hanabi::keys::kUp)) delta = -1;
            if (delta != 0) {
                f = cat::focus_step_in_zone(f, stops, delta);
                write_focus(app, f);
                if (f.zone == cat::Zone::Nav && !stops.searching)
                    select_pane_from_nav(app, f.index);
                return;
            }
        }

        if (f.zone == cat::Zone::Search &&
            hanabi::keys::pressed(hanabi::keys::kDown) &&
            stops.nav_stops() > 0) {
            write_focus(app, cat::Focus{cat::Zone::Nav, 0});
            return;
        }

        const bool enter = app.activate == ActivateIntent::Settings;
        const bool space = f.zone != cat::Zone::Search &&
                           hanabi::keys::pressed(hanabi::keys::kSpace);
        if (!enter && !space) return;

        if (f.zone == cat::Zone::Nav) {
            if (stops.searching) {
                if (f.index < static_cast<int>(hits.size()))
                    reveal(app, hits[static_cast<size_t>(f.index)]);
            } else {
                select_pane_from_nav(app, f.index);
            }
            return;
        }
        if (f.zone == cat::Zone::Content &&
            f.index < static_cast<int>(paneRows.size())) {
            pendingActivate_ = paneRows[static_cast<size_t>(f.index)]->id;
        }
    }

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
                             AppComponent& app, float navW, float bodyW) {
        const float labelW = navW;
        auto row = div(ctx, mk(parent, 400),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kSearchRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_search_row"));

        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label("Search settings")
                .with_size(ComponentSize{pixels(labelW - kNavGutter),
                                         pixels(kRowNameH)})
                .with_margin(Margin{.left = pixels(4)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("settings_search_label"));

        (void)bodyW;
        const float fieldW =
            std::max(80.0f, full_content_w() - (labelW > 0.0f ? labelW : 0.0f));
        auto chrome = hanabi::surface::field(fieldW, 11);
        auto input = hanabi::ui::edged_text_input(
            ctx, mk(row.ent(), 2), app.settingsQuery, chrome,
            "settings_search",
            hanabi::surface::kFieldH * hanabi::surface::kFieldFontRatio);
        hanabi::a11y::set_name(input.ent(), "Search settings");
        searchFieldId_ = focusable_field(input.ent());
        const bool pressedInField =
            ctx.mouse.just_pressed &&
            input.ent().has<afterhours::ui::UIComponent>() &&
            afterhours::ui::is_mouse_inside(
                ctx.mouse.pos, input.ent()
                                   .get<afterhours::ui::UIComponent>()
                                   .rect());
        if (pressedInField &&
            app.settingsFocusZone != static_cast<int>(cat::Zone::Search)) {
            app.settingsFocusZone = static_cast<int>(cat::Zone::Search);
            app.settingsFocusIndex = 0;
            searchFocusFrames_ = 2;
        }
    }

    void render_nav(UIContext<InputAction>& ctx, Entity& parent,
                    AppComponent& app, cat::Pane selected, float navW,
                    float bodyH, bool rail, const cat::Focus& focus,
                    bool hosted = false) {
        auto columnCfg =
            ComponentConfig{}
                .with_size(ComponentSize{pixels(navW),
                                         hosted && bodyH <= 0.0f ? children()
                                                                 : pixels(bodyH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(hosted ? "sb_settings_nav" : "settings_nav");
        if (!hosted || bodyH > 0.0f) columnCfg.with_overflow(Overflow::Scroll, Axis::Y);
        auto col = div(ctx, mk(parent, hosted ? 61 : 1), columnCfg);

        int id = 1;
        cat::Group heading = cat::Group::App;
        bool first = true;
        // The row to keep in view when the hosted list scrolls: the focused
        // one, else the selected one -- revealed once each time it changes,
        // so a reader's own scrolling is not fought every frame.
        afterhours::EntityID revealRow = -1;
        int listedAt = -1;
        for (size_t i = 0; i < cat::kPanes.size(); ++i) {
            const cat::PaneInfo& info = cat::kPanes[i];
            if (!info.listed) continue;
            ++listedAt;
            if (!rail && (first || info.group != heading)) {
                heading = info.group;
                first = false;
                div(ctx, mk(col.ent(), id++),
                    ComponentConfig{}
                        .with_label(cat::group_heading(info.group))
                        .with_size(ComponentSize{pixels(navW - kNavGutter),
                                                 pixels(kNavGroupH)})
                        .with_margin(Margin{.top = pixels(listedAt == 0 ? 2 : 10),
                                            .bottom = pixels(2), .left = pixels(8)})
                        .with_align_items(AlignItems::Center)
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::MD)
                        .with_font_weight(theme::type::EMPHASIS)
                        .with_alignment(TextAlignment::Left)
                        .with_roundness(0.0f)
                        .with_debug_name(std::string("settings_navgrp_") +
                                         cat::group_heading(info.group)));
            }

            const bool isSelected = info.pane == selected;
            const bool isFocused = focus.zone == cat::Zone::Nav &&
                                   focus.index == listedAt;
            // Hosted, the rows sit on the sidebar; in the sheet, on the panel.
            const theme::Color rowSurface =
                hosted ? theme::chrome::sidebar() : theme::panel_bg();
            // The row's text is drawn by hand beside its glyph (below):
            // a button's own label ignores padding (gap #75), so the label
            // and the glyph landed on the same pixels. The button keeps a
            // blank label for its hit box, focus and activation.
            const theme::Color rowInk =
                isSelected ? theme::text_primary() : theme::text_secondary();
            const std::string rowText = info.label;
            const std::string rowIcon = info.icon;
            auto cfg =
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(navW - kNavGutter),
                                             pixels(kNavRowH)})
                    .with_margin(Margin{.bottom = pixels(2), .left = pixels(4)})
                    // The selected row is a WASH, not a filled button: the
                    // reference lays its accent at 25% over the surface
                    // (HoverHighlight.selectedOpacity) and lifts the text
                    // to full, so the row reads as "you are here" without
                    // shouting over the pane it names. `selected_on` is
                    // that rule already -- the shelf uses it -- and the
                    // pane list now says the same thing the same way.
                    .with_custom_background(
                        isSelected ? theme::chrome::selected_on(rowSurface)
                                   : (isFocused ? theme::row_hover_on(rowSurface)
                                                : rowSurface))
                    .with_custom_hover_bg(isSelected
                                              ? theme::chrome::selected_on(rowSurface)
                                              : theme::row_hover_on(rowSurface))
                    .with_custom_text_color(isSelected ? theme::text_primary()
                                                       : theme::text_secondary())
                    .with_font_size(theme::type::MD)
                    .with_alignment(TextAlignment::Left)
                    .with_align_items(AlignItems::Center)
                    // Room for the leading glyph: 10 in, a 16 glyph, 8 gap.
                    // The reference's pane rows all carry one
                    // (SettingsView.icon, captured at bffecaf6); a list of
                    // bare words is not that list.
                    .with_on_draw_fg([rowIcon, rowText, rowInk, isSelected](RectangleType rc) {
                        // A 12 glyph centred in an 18 slot that starts 8 in,
                        // then 10 of air before the label: the reference's
                        // pane row, measured rather than approximated.
                        hanabi::icons::draw_fg(rowIcon, "", rowInk, 12.0f, 0.0f,
                                               /*x_anchor=*/11.0f)(rc);
                        const float px = hanabi::viewport::px(theme::type::MD);
                        (void)isSelected;
                        afterhours::draw_text(
                            rowText.c_str(), rc.x + hanabi::viewport::px(36.0f),
                            rc.y + (rc.height - px) * 0.5f, px, rowInk);
                    })
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(3.0f)
                    .with_debug_name((hosted ? std::string("sb_settings_nav_")
                                             : std::string("settings_nav_")) +
                                     info.slug);
            auto btn = button(ctx, mk(col.ent(), id++), cfg);
            if (isFocused) focusAnchor_ = btn.ent().id;
            if (isFocused || (isSelected && focus.zone != cat::Zone::Nav))
                revealRow = btn.ent().id;
            hanabi::a11y::set_name(
                btn.ent(),
                std::string(info.label) + (isSelected ? ", selected" : ""));
            if (btn) {
                select_pane(app, info.pane);
                if (hosted) {
                    if (std::getenv("HANABI_DUMP"))
                        std::fprintf(stderr, "settings reopen: nav button %s (focus=%lld)\n",
                                     info.slug, static_cast<long long>(ctx.focus_id));
                    app.requestOpenTab =
                        model::surface_tab_id(model::Surface::Settings);
                    app.requestOpenTabKeep = true;
                }
            }
        }
        if (hosted && bodyH > 0.0f && revealRow >= 0)
            reveal_in(col.ent(), revealRow, bodyH);
    }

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
                        float navW, float bodyH, const cat::Focus& focus) {
        auto col = div(ctx, mk(parent, 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(navW), pixels(bodyH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_overflow(Overflow::Scroll, Axis::Y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_results"));

        if (hits.empty()) {
            div(ctx, mk(col.ent(), 1),
                ComponentConfig{}
                    .with_label("No settings match \xe2\x80\x9c" + app.settingsQuery + "\xe2\x80\x9d")
                    .with_size(ComponentSize{pixels(navW - kNavGutter),
                                             pixels(kNavRowH)})
                    .with_margin(Margin{.top = pixels(6), .left = pixels(4)})
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("settings_results_empty"));
            div(ctx, mk(col.ent(), 2),
                ComponentConfig{}
                    .with_label("\xe2\x80\x9c" + app.settingsQuery + "\xe2\x80\x9d")
                    .with_size(ComponentSize{pixels(navW - kNavGutter),
                                             pixels(18)})
                    .with_margin(Margin{.left = pixels(4)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("settings_results_echo"));
            return;
        }

        for (size_t i = 0; i < hits.size(); ++i) {
            const cat::Hit& hit = hits[i];
            const bool isFocused = focus.zone == cat::Zone::Nav &&
                                   focus.index == static_cast<int>(i);
            auto cfg =
                hanabi::surface::option_row(navW - kNavGutter, kResultRowH,
                                            isFocused, 11)
                    .with_margin(Margin{.top = pixels(i == 0 ? 6 : 2),
                                        .left = pixels(4)})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_padding(Padding{.top = pixels(3), .left = pixels(8),
                                          .bottom = pixels(3),
                                          .right = pixels(6)})
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_debug_name("settings_result_" + std::to_string(i));
            auto res = div(ctx, mk(col.ent(), 100 + static_cast<int>(i)), cfg);
            res.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            const bool clicked =
                res.ent().get<afterhours::ui::HasClickListener>().down;
            hanabi::a11y::set_name(res.ent(),
                                   std::string(hit.title()) + ", in " +
                                       cat::pane_info(hit.pane()).label);

            div(ctx, mk(res.ent(), 1),
                ComponentConfig{}
                    .with_label(hit.title())
                    .with_size(ComponentSize{pixels(navW - kNavGutter - 16.0f),
                                             pixels(17)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_render_layer(11)
                    .with_debug_name("settings_result_title_" +
                                     std::to_string(i)));
            div(ctx, mk(res.ent(), 2),
                ComponentConfig{}
                    .with_label(std::string(cat::pane_info(hit.pane()).label) + "  \xc2\xb7  " +
                                (hit.gap != nullptr ? cat::badge_label(hit.gap->badge)
                                                    : cat::origin_mark(hit.row->origin)))
                    .with_size(ComponentSize{pixels(navW - kNavGutter - 16.0f),
                                             pixels(15)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_render_layer(11)
                    .with_debug_name("settings_result_pane_" +
                                     std::to_string(i)));
            if (clicked) {
                reveal(app, hit);
                return;
            }
        }
    }

    void render_pane_column(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, cat::Pane pane,
                            const std::vector<const cat::Row*>& rows,
                            float colW, float bodyH, const cat::Focus& focus,
                            bool searching) {
        // A grouped form does not stretch: its content has a maximum width
        // and sits centred in the pane (the reference's Form(.grouped),
        // measured on its Appearance capture at a 1000-wide pane: cards 703
        // wide, ~148 each side). Narrower panes use what they have.
        constexpr float kFormMaxW = 704.0f;
        const float avail = std::max(120.0f, colW - kPadH - kScrollbarW);
        const float inner = std::min(avail, kFormMaxW);
        const float sideGap = kPadH + std::max(0.0f, (avail - inner) * 0.5f);
        auto col = div(ctx, mk(parent, 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(colW), pixels(bodyH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_overflow(Overflow::Scroll, Axis::Y)
                .with_padding(Padding{.top = pixels(2),
                                      .left = pixels(sideGap),
                                      .bottom = pixels(kPaneFoot)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_pane_scroll"));
        Entity& p = col.ent();
        // Each pane keeps its own place, across a switch of pane and a trip
        // to another tab (ui/scroll_memory.h, afterhours_gaps.md #163).
        keep_scroll_place(col.ent(), paneScroll_, static_cast<int>(pane));

        const cat::PaneInfo& info = cat::pane_info(pane);
        // The pane names itself in every host. An older capture had the
        // sidebar's lit row doing that job, but the reference's December
        // tab draws "General" over its cards at 16 semibold, 14 above and
        // 2 below, with no summary under it and no rule.
        div(ctx, mk(p, 1),
            ComponentConfig{}
                .with_label(info.label)
                .with_size(ComponentSize{pixels(inner), pixels(20)})
                .with_margin(Margin{.top = pixels(14), .bottom = pixels(2)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::HEADING)
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("settings_pane_title"));

        if (pane == cat::Pane::Notifications)
            render_notification_blocking(ctx, p, inner);
        render_origin_legend(ctx, p, pane, inner);

        // One card per section, the section's title outside and above it.
        // The reference's grouped form leaves its insets, card radius and
        // row height to macOS, so these are Hanabi's explicit choices
        // rather than numbers cited from source: 16 of card padding, a 12
        // radius, 24 between groups. What source does state -- the heading
        // above, the origin column, help as its own row -- is kept exact.
        constexpr float kCardPad = 16.0f;
        constexpr float kCardRadius = 12.0f;
        constexpr float kSectionTitleH = 15.0f;
        active_col_w_ = inner - kCardPad * 2.0f;
        int cardId = 7;
        std::string openSection;
        Entity* cardEnt = nullptr;
        for (size_t i = 0; i < rows.size(); ++i) {
            const cat::Row& row = *rows[i];
            const std::string section = row.section;
            if (cardEnt == nullptr || section != openSection) {
                openSection = section;
                if (!section.empty()) {
                    auto heading = div(ctx, mk(p, cardId++),
                        ComponentConfig{}
                            .with_label(section)
                            .with_size(ComponentSize{pixels(inner), pixels(kSectionTitleH)})
                            .with_transparent_bg()
                            .with_custom_text_color(theme::text_primary())
                            .with_font_size(theme::type::MD)
                            .with_font_weight(theme::type::EMPHASIS)
                            .with_alignment(TextAlignment::Left)
                            .with_margin(Margin{.top = pixels(18), .bottom = pixels(6),
                                                .left = pixels(4)})
                            .with_debug_name("settings_section_" + slug(section)));
                    // A heading to a screen reader, as the reference's
                    // Section title is.
                    hanabi::a11y::set_name(heading.ent(), section,
                                           hanabi::a11y::Role::Heading);
                }
                auto card = div(ctx, mk(p, cardId++),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(inner), children()})
                        .with_flex_direction(FlexDirection::Column)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_padding(Padding{.top = pixels(6.0f),
                                              .right = pixels(kCardPad),
                                              .bottom = pixels(6.0f),
                                              .left = pixels(kCardPad)})
                        .with_margin(Margin{.bottom = pixels(6)})
                        .with_custom_background(theme::panel_bg_2())
                        .with_border(theme::border(), pixels(1.0f))
                        .with_corner_radius(kCardRadius)
                        .with_debug_name(section.empty()
                                             ? std::string("settings_card")
                                             : "settings_card_" + slug(section)));
                cardEnt = &card.ent();
                cardRowAt_ = 0;
            }
            const bool isFocused = !searching &&
                                   focus.zone == cat::Zone::Content &&
                                   focus.index == static_cast<int>(i);
            const bool activate = pendingActivate_ == row.id;
            render_row(ctx, *cardEnt, app, row, isFocused, activate);
        }
        pendingActivate_.clear();
        render_pane_extras(ctx, p, app, pane);
        render_gap_note(ctx, p, app, pane, inner);
        active_col_w_ = 0.0f;
        if (app.settingsRevealFrames > 0)
            scroll_reveal_into_view(col.ent(), bodyH);
    }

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
            case cat::Origin::Device: return theme::text_secondary();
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
                              cat::Pane pane, float inner) {
        const auto origins = cat::origins_in(pane);
        if (origins.empty()) return;
        auto card = div(ctx, mk(parent, 5),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(inner), pixels(34)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(16), .left = pixels(16)})
                .with_margin(Margin{.top = pixels(10)})
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::border(), pixels(1.0f))
                .with_corner_radius(12.0f)
                .with_debug_name("settings_origin_legend"));
        int k = 1;
        for (const cat::Origin o : origins) {
            const std::string text = cat::origin_mark(o);
            div(ctx, mk(card.ent(), k++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(14), pixels(14)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_on_draw_fg([o](RectangleType rc) { draw_origin_mark(rc, o); })
                    .with_debug_name("settings_origin_mark_" +
                                     std::to_string(static_cast<int>(o))));
            div(ctx, mk(card.ent(), k++),
                ComponentConfig{}
                    .with_label(text)
                    .with_size(ComponentSize{
                        pixels(std::ceil(theme::text_px(text.c_str(), theme::type::XS)) + 12.0f),
                        pixels(14)})
                    .with_margin(Margin{.left = pixels(4), .right = pixels(12)})
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::XS)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("settings_origin_capsule_" +
                                     std::to_string(static_cast<int>(o))));
        }
    }

    // What this pane does not have, outside the cards. A disabled row in a
    // grouped form reads as "you disabled this", so the admission gets its
    // own note: a small heading, then a name, a sentence and a status pill
    // for each gap. Nothing here takes a press.
    void render_gap_note(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app, cat::Pane pane, float inner) {
        const auto gaps = cat::gaps_in(pane);
        if (gaps.empty()) return;
        div(ctx, mk(parent, 950),
            ComponentConfig{}
                .with_label("NOT IN HANABI YET")
                .with_size(ComponentSize{pixels(inner), pixels(14)})
                .with_margin(Margin{.top = pixels(20), .bottom = pixels(4),
                                    .left = pixels(4)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::XS)
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("settings_gap_heading"));
        int id = 951;
        for (const cat::Gap* g : gaps) {
            const bool revealed = app.settingsRevealRow == g->id;
            auto row = div(ctx, mk(parent, id++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(inner), children()})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_padding(Padding{.top = pixels(4), .left = pixels(4),
                                          .bottom = pixels(4), .right = pixels(4)})
                    .with_custom_background(revealed ? theme::hover_bg()
                                                     : theme::panel_bg())
                    .with_corner_radius(6.0f)
                    .with_debug_name(std::string("settings_gap_") + g->id));
            if (revealed) focusAnchor_ = row.ent().id;
            hanabi::a11y::set_name(row.ent(),
                                   std::string(g->title) + ". " + g->detail);
            auto titleRow = div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(inner - 8.0f), pixels(16)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_justify_content(JustifyContent::SpaceBetween)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name(std::string("settings_gap_title_") + g->id));
            const std::string badge = cat::badge_label(g->badge);
            const float badgeW =
                std::ceil(theme::text_px(badge.c_str(), theme::type::XS)) + 14.0f;
            div(ctx, mk(titleRow.ent(), 1),
                ComponentConfig{}
                    .with_label(g->title)
                    .with_size(ComponentSize{pixels(inner - 16.0f - badgeW), pixels(16)})
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::MD)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name(std::string("settings_gap_name_") + g->id));
            div(ctx, mk(titleRow.ent(), 2),
                ComponentConfig{}
                    .with_label(badge)
                    .with_size(ComponentSize{pixels(badgeW), pixels(16)})
                    .with_custom_background(theme::panel_bg_2())
                    .with_border(theme::border(), pixels(1.0f))
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::XS)
                    .with_alignment(TextAlignment::Center)
                    .with_corner_radius(8.0f)
                    .with_debug_name(std::string("settings_gap_badge_") + g->id));
            const float held = active_col_w_;
            active_col_w_ = inner - 8.0f;
            help_line(ctx, row.ent(), 2, g->detail,
                      std::string("settings_gap_detail_") + g->id);
            active_col_w_ = held;
        }
    }

    void render_row(UIContext<InputAction>& ctx, Entity& parent,
                    AppComponent& app, const cat::Row& row, bool focused,
                    bool activate) {
        if (cardRowAt_ > 0)
            div(ctx, mk(parent, 9000 + cardRowAt_),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(content_w()), pixels(1)})
                    .with_margin(Margin{.top = pixels(4), .bottom = pixels(4)})
                    .with_custom_background(theme::border())
                    .with_roundness(0.0f)
                    .with_debug_name("settings_row_rule_" + std::to_string(cardRowAt_)));
        ++cardRowAt_;
        pendingRowLine_ = nullptr;
        rowFocused_ = focused;
        rowOrigin_ = row.origin;
        rowActivate_ = activate;
        revealRow_ = app.settingsRevealRow == row.id;
        rowTitle_ = row.title;
        const std::string_view id = row.id;

        if (id == "send_key") render_send_key_row(ctx, parent, app);
        else if (id == "new_line") render_new_line_row(ctx, parent, app);
        else if (id == "restore_tabs") render_restore_tabs_row(ctx, parent, app);
        else if (id == "confirm_quit") render_confirm_quit_row(ctx, parent, app);
        else if (id == "native_diffs") render_native_diffs_row(ctx, parent, app);
        else if (id == "open_items_in") render_open_items_row(ctx, parent, app);
        else if (id == "timestamps") render_timestamps_row(ctx, parent, app);
        else if (id == "bare_replies")
            render_notify_kind_row(ctx, parent, 9, "Agent replies without bubbles",
                                   "settings_bare_replies", Settings::get().get_bare_replies(),
                                   [](bool v) { Settings::get().set_bare_replies(v); });
        else if (id == "escape_stops") render_escape_stops_row(ctx, parent, app);
        else if (id == "apply_mode") render_apply_mode_row(ctx, parent, app);
        else if (id == "inbox_triage") render_inbox_triage_row(ctx, parent, app);
        else if (id == "sort_order") render_sort_order_row(ctx, parent, app);
        else if (id == "group_by") render_group_by_row(ctx, parent, app);
        else if (id == "only_ungrouped") render_only_ungrouped_row(ctx, parent, app);
        else if (id == "station_layout") render_station_layout_row(ctx, parent, app);
        else if (id == "theme_rotate") render_theme_rotate_row(ctx, parent, app);
        else if (id == "transcript_width") render_transcript_width_row(ctx, parent, app);
        else if (id == "context_detail") render_context_detail_row(ctx, parent, app);
        else if (id == "disclosure_chips") render_disclosure_chips_row(ctx, parent, app);
        else if (id == "font") render_font_row(ctx, parent, app);
        else if (id == "font_weight") render_font_weight_row(ctx, parent, app);
        else if (id == "line_spacing") render_line_spacing_row(ctx, parent, app);
        else if (id == "text_size") render_text_size_row(ctx, parent, app);
        else if (id == "icon_set") render_icon_set_row(ctx, parent, app);
        else if (id == "palette") render_palette_row(ctx, parent, app);
        else if (id == "user_font") render_user_font_row(ctx, parent, app);
        else if (id == "user_text_size") render_side_size_row(ctx, parent, app, true);
        else if (id == "assistant_text_size") render_side_size_row(ctx, parent, app, false);
        else if (id == "assistant_font")
            render_assistant_font_row(ctx, parent, app);
        else if (id == "minimap_marks")
            render_minimap_marks_row(ctx, parent, app);
        else if (id == "accent") render_accent_row(ctx, parent, app);
        else if (id == "highlight") render_highlight_row(ctx, parent, app);
        else if (id == "thread_colours")
            render_notify_kind_row(ctx, parent, 4, "Thread colours",
                                   "settings_thread_colours", Settings::get().get_thread_colours(),
                                   [](bool v) { Settings::get().set_thread_colours(v); });
        else if (id == "needs_you_first")
            render_notify_kind_row(ctx, parent, 7, "Needs you first",
                                   "settings_needs_you_first", Settings::get().get_needs_you_first(),
                                   [](bool v) { Settings::get().set_needs_you_first(v); });
        else if (id == "show_hidden")
            render_notify_kind_row(ctx, parent, 8, "Show hidden sessions",
                                   "settings_show_hidden", Settings::get().get_show_hidden_sessions(),
                                   [](bool v) { Settings::get().set_show_hidden_sessions(v); });
        else if (id == "background") render_background_row(ctx, parent, app);
        else if (id == "background_dim") render_background_dim_row(ctx, parent, app);
        else if (id == "reasoning") render_reasoning_row(ctx, parent, app);
        else if (id == "fold_long") render_foldlong_row(ctx, parent, app);
        else if (id == "compress_runs")
            render_notify_kind_row(ctx, parent, 6, "Fold unattended work into one line",
                                   "settings_compress_runs", Settings::get().get_compress_runs(),
                                   [](bool v) { Settings::get().set_compress_runs(v); });
        else if (id == "date_dividers") render_date_dividers_row(ctx, parent, app);
        else if (id == "subagents") render_subagents_row(ctx, parent, app);
        else if (id == "yap") render_yap_row(ctx, parent, app);
        else if (id == "jump_latest") render_jump_latest_row(ctx, parent, app);
        else if (id == "find_newest") render_find_newest_row(ctx, parent, app);
        else if (id == "auto_name_threads") render_auto_name_threads_row(ctx, parent, app);
        else if (id == "send_chords") render_send_chords_row(ctx, parent, app);
        else if (id == "changed_file_rows") render_changed_file_rows_row(ctx, parent, app);
        else if (id == "diff_cards") render_diff_cards_row(ctx, parent, app);
        else if (id == "minimap") render_minimap_row(ctx, parent, app);
        else if (id == "quiet_preset") render_quiet_preset_row(ctx, parent, app);
        else if (id == "notify_show") render_notify_show_row(ctx, parent, app);
        else if (id == "spoken_alerts")
            render_notify_kind_row(ctx, parent, 21, "Speak notifications aloud",
                                   "settings_spoken_alerts", Settings::get().get_spoken_alerts(),
                                   [](bool v) {
                                       Settings::get().set_spoken_alerts(v);
                                       if (v) native_request_focus_permission();
                                   });
        else if (id == "spoken_blocked")
            render_notify_kind_row(ctx, parent, 22, "Speak blocked runs",
                                   "settings_spoken_blocked", Settings::get().get_spoken_blocked(),
                                   [](bool v) { Settings::get().set_spoken_blocked(v); });
        else if (id == "spoken_waiting")
            render_notify_kind_row(ctx, parent, 23, "Speak runs waiting on you",
                                   "settings_spoken_waiting", Settings::get().get_spoken_waiting(),
                                   [](bool v) { Settings::get().set_spoken_waiting(v); });
        else if (id == "spoken_finished")
            render_notify_kind_row(ctx, parent, 24, "Speak finished runs",
                                   "settings_spoken_finished", Settings::get().get_spoken_finished(),
                                   [](bool v) { Settings::get().set_spoken_finished(v); });
        else if (id == "run_music")
            render_notify_kind_row(ctx, parent, 25, "Music while a run works",
                                   "settings_run_music", Settings::get().get_run_music(),
                                   [](bool v) { Settings::get().set_run_music(v); });
        else if (id == "dock_badge")
            render_notify_kind_row(ctx, parent, 26, "Dock badge",
                                   "settings_dock_badge", Settings::get().get_dock_badge(),
                                   [](bool v) { Settings::get().set_dock_badge(v); });
        else if (id == "menu_bar_counts")
            render_notify_kind_row(ctx, parent, 27,
                                   "Show working, needs-you and your next meeting",
                                   "settings_menu_bar_counts", Settings::get().get_menu_bar_counts(),
                                   [](bool v) { Settings::get().set_menu_bar_counts(v); });
        else if (id == "notify_sound") render_notification_row(ctx, parent, app);
        else if (id == "quiet_hours") render_quiet_hours_row(ctx, parent, app);
        else if (id == "run_chime") render_run_chime_row(ctx, parent, app);
        else if (id == "notify_subagents")
            render_notify_subagents_row(ctx, parent, app);
        else if (id == "notify_finished")
            render_notify_kind_row(ctx, parent, 1, "A run finished", "settings_notify_finished",
                                   Settings::get().get_notify_finished(),
                                   [](bool v) { Settings::get().set_notify_finished(v); });
        else if (id == "notify_blocked")
            render_notify_kind_row(ctx, parent, 2, "A run is blocked", "settings_notify_blocked",
                                   Settings::get().get_notify_blocked(),
                                   [](bool v) { Settings::get().set_notify_blocked(v); });
        else if (id == "notify_waiting")
            render_notify_kind_row(ctx, parent, 3, "A run is waiting on you", "settings_notify_waiting",
                                   Settings::get().get_notify_waiting(),
                                   [](bool v) { Settings::get().set_notify_waiting(v); });
        else if (id == "notify_updates")
            render_notify_kind_row(ctx, parent, 5, "An app update is ready", "settings_notify_updates",
                                   Settings::get().get_notify_updates(),
                                   [](bool v) { Settings::get().set_notify_updates(v); });
        else if (id == "usage_data") render_usage_data_row(ctx, parent, app);
        else if (id == "disk_usage") render_cache_row(ctx, parent, app);
        else if (id == "disk_cap") render_cache_limit_row(ctx, parent, app);
        else if (id == "export") render_export_row(ctx, parent, app);
        else if (id == "export_prefs") render_export_prefs_row(ctx, parent, app);
        else if (id == "import_prefs") render_import_prefs_row(ctx, parent, app);
        else if (id == "endpoint") render_endpoint_row(ctx, parent, app);
        else if (id == "identity") render_account_row(ctx, parent, app);
        else if (id == "memory_backend") render_memory_backend_row(ctx, parent, app);
        else if (id == "auto_archive") render_autoarchive_row(ctx, parent, app);
        else if (id == "default_model") render_default_model_row(ctx, parent, app);
        else if (id == "default_effort")
            render_default_effort_row(ctx, parent, app);
        else if (id == "slash_commands")
            render_slash_commands_row(ctx, parent, app);
        else if (id == "templates") render_templates_row(ctx, parent, app);
        else if (id == "memory_files") render_memory_files_row(ctx, parent, app);
        else if (id == "restore_views") render_restore_views_row(ctx, parent, app);
        else if (id == "memory_usage") render_memory_usage_row(ctx, parent, app);
        else if (id == "notifications_permission")
            render_permission_row(ctx, parent, app, true);
        else if (id == "screen_recording")
            render_permission_row(ctx, parent, app, false);
        else if (id == "report_bug") render_report_bug_row(ctx, parent, app);
        else if (id == "autocompact") render_autocompact_row(ctx, parent, app);
        else if (id == "labs_web") render_labs_web_row(ctx, parent, app);
        else if (id == "debug_build") render_debug_build_row(ctx, parent, app);
        else if (id == "debug_gates") render_debug_gates_row(ctx, parent, app);
        else if (id == "version") render_version_row(ctx, parent, app);

        // The help sentence as its own row, where a switch needs one to be
        // understood. Kept beside the dispatch rather than in each renderer
        // so a row cannot quietly lose its explanation in a refactor.
        const char* help = "";
        if (id == "compress_runs")
            help = "Unattended work folds to a single status line; open it for the "
                   "full run. Questions, approvals and messages are never folded.";
        else if (id == "restore_tabs")
            help = "On, Hanabi reopens the tabs you had open. Unsent drafts come "
                   "back with them.";
        else if (id == "confirm_quit")
            help = "Only Cmd+Q asks. Quitting from the menu never does.";
        else if (id == "notify_show")
            help = "A conversation that finishes, blocks, or starts waiting on you, "
                   "and a waiting app update, are set under Tell me when; new "
                   "installs start with them off. Off here means Hanabi posts none "
                   "of them. The chime is separate, because a copy that cannot "
                   "hold a notification grant has nothing else.";
        else if (id == "notify_sound")
            help = "One chat can differ: right-click it and choose Sound to give it "
                   "its own tone, or Silent to keep its banners without the sound. "
                   "A chat with no pick follows the switches on this page. "
                   "\"Notify me when finished\", in the same menu, pops up once "
                   "when its current run ends -- silently, unless that chat has "
                   "a tone -- even with the finished switch below turned off.";
        else if (id == "spoken_alerts")
            help = "The Mac's voice says the kind and the thread's name, never a "
                   "reply. A Focus silences it, turning this on is what asks "
                   "for Focus permission, and a Sensitive thread contributes "
                   "its kind alone.";
        else if (id == "run_music")
            help = "A quiet synthesised loop for the conversation in front of "
                   "you, only while this app is.";
        else if (id == "dock_badge")
            help = "Attention and nothing else: blocked, waiting and failed. "
                   "Muted, hidden, archived, snoozed and Sensitive threads "
                   "never count.";
        else if (id == "menu_bar_counts")
            help = "Working and needs-you beside the menu-bar glyph. This "
                   "client has no calendar yet, so no meeting time joins them; "
                   "when one does it will be a time alone, never a name.";
        else if (id == "run_chime")
            help = "The tone your account carries, so a sound you picked on the web "
                   "is the one this Mac plays. Quiet hours still silence it.";
        else if (id == "sort_order")
            help = "Recent activity and Oldest first follow your account. Newest "
                   "first has no spelling on the web, so it stays on this Mac.";
        else if (id == "usage_data")
            help = "The choices the web keeps too: the chime, the finished banner "
                   "and the sidebar sort order. Everything else in Settings stays "
                   "here, and nothing about your usage is sent either way.";
        else if (id == "send_chords")
            help = "Behind this switch, modifier chords queue a message or send it "
                   "now while a turn runs. Hover Send to see them.";
        else if (id == "yap" || id == "memory_backend" || id == "auto_archive")
            help = "Only a backend you configured with a settings write path "
                   "receives this. agentcloud has no key for it, so the choice "
                   "stays on this Mac.";
        else if (id == "timestamps")
            help = "The time on each message, and the age a sidebar row carries.";
        else if (id == "escape_stops")
            help = "Off, Esc clears the composer and leaves the run alone.";
        else if (id == "native_diffs")
            help = "Off, a diff opens in your browser even when items open here.";
        if (*help != 0)
            help_line(ctx, parent, 9200 + cardRowAt_, help,
                      std::string("settings_help_") + std::string(id));

        // A row whose renderer anchors nothing (templates, a readout) still
        // has to be revealable, so its title line stands in.
        if (rowFocused_ && focusAnchor_ == 0 && rowLine_ != nullptr)
            focusAnchor_ = rowLine_->id;
        rowLine_ = nullptr;
        rowFocused_ = false;
        rowActivate_ = false;
        revealRow_ = false;
        rowTitle_.clear();
        rowOrigin_ = cat::Origin::Device;
    }

    void render_global_rows(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app) {
        int id = 860;
        for (const auto& item : hanabi::globals::kDefinitions) {
            const bool on = Settings::get().get_global_enabled(item.slot);
            const bool armed =
                app.globalRecording == static_cast<int>(item.slot);
            auto row = div(ctx, mk(parent, id++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(content_w()), pixels(30)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name(std::string("settings_global_row_") +
                                     std::string(item.key)));
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(std::string(item.title))
                    .with_size(ComponentSize{pixels(content_w() - 190.0f),
                                             pixels(22)})
                    .with_transparent_bg()
                    .with_custom_text_color(on ? theme::text_primary()
                                               : theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name(std::string("settings_global_label_") +
                                     std::string(item.key)));

            const std::string chord =
                armed ? "Press shortcut..."
                      : hanabi::shortcuts::display(
                            Settings::get().get_global_shortcut(item.slot));
            const bool caps =
                on && !armed && !hanabi::keycaps::split(chord).empty();
            auto recorder = button(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_label(caps ? "" : on ? chord : "Off")
                    .with_size(ComponentSize{pixels(110), pixels(26)})
                    .with_margin(Margin{.right = pixels(8)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_padding(Padding{.left = pixels(6)})
                    .with_custom_background(armed ? theme::selected_bg()
                                                  : theme::panel_bg_2())
                    .with_custom_hover_bg(
                        theme::hover_over(theme::panel_bg_2()))
                    .with_border(armed ? theme::accent() : theme::border(),
                                 pixels(1.0f))
                    .with_custom_text_color(on ? theme::text_secondary()
                                               : theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_corner_radius(hanabi::surface::kControlCorner)
                    .with_debug_name(std::string("settings_global_record_") +
                                     std::string(item.key)));
            if (caps)
                keycap_row::render(ctx, recorder.ent(), 1, chord,
                                   std::string("settings_global_keys_") +
                                       std::string(item.key),
                                   true);
            if (recorder && on) {
                app.globalRecording = static_cast<int>(item.slot);
                app.shortcutRecording = -1;
                app.globalMessage.clear();
                ctx.set_focus(recorder.ent().id);
            }

            auto toggle = button(ctx, mk(row.ent(), 3),
                ComponentConfig{}
                    .with_label(on ? "On" : "Off")
                    .with_size(ComponentSize{pixels(58), pixels(26)})
                    .with_custom_background(on ? theme::button_primary()
                                               : theme::button_secondary())
                    .with_custom_hover_bg(on ? theme::button_primary()
                                             : theme::button_hover_on(theme::panel_bg_2()))
                    .with_custom_text_color(on ? theme::on_accent()
                                               : theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(hanabi::surface::kControlCorner)
                    .with_debug_name(std::string("settings_global_switch_") +
                                     std::string(item.key)));
            hanabi::a11y::set_name(toggle.ent(),
                                   std::string(item.title) + " shortcut " +
                                       (on ? "on" : "off"));
            if (toggle) {
                Settings::get().set_global_enabled(item.slot, !on);
                if (armed) app.globalRecording = -1;
                apply_globals_or_revert(app, item.slot);
            }

            const std::string note =
                (!app.globalMessage.empty() && armed)
                    ? app.globalMessage
                    : (on ? std::string(item.help)
                          : std::string("Off — these keys go back to every "
                                        "other app."));
            div(ctx, mk(parent, id++),
                ComponentConfig{}
                    .with_label(note)
                    .with_size(ComponentSize{pixels(content_w()), pixels(16)})
                    .with_transparent_bg()
                    .with_custom_text_color(
                        (!app.globalMessage.empty() && armed)
                            ? theme::tag_blocked_fg()
                            : theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name(std::string("settings_global_note_") +
                                     std::string(item.key)));
        }
        render_capture_hotkey_row(ctx, parent, app, id);
        if (app.globalRecording >= 0) capture_global(app);
    }

    // Screenshot to composer (Knots kt-8uce): the fixed chord and its switch.
    // Its own row rather than a third recorder: it is the one chord held while
    // the app is in the background, so it is off until asked for, and says so.
    void render_capture_hotkey_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app, int& id) {
        (void)app;
        namespace sc = hanabi::screen_capture;
        const bool on = Settings::get().get_capture_hotkey_enabled();
        // Drawn like the global rows above it: label, the chord, the switch.
        auto row = div(ctx, mk(parent, id++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(30)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_capture_row"));
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label("Screenshot to composer")
                .with_size(ComponentSize{pixels(content_w() - 190.0f), pixels(22)})
                .with_transparent_bg()
                .with_custom_text_color(on ? theme::text_primary() : theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("settings_capture_label"));
        // The chord is fixed (the reference's; never macOS's own Cmd+Shift+3/4/5).
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(sc::kChordLabel)
                .with_size(ComponentSize{pixels(110), pixels(26)})
                .with_margin(Margin{.right = pixels(8)})
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::border(), pixels(1.0f))
                .with_custom_text_color(on ? theme::text_secondary() : theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_debug_name("settings_capture_chord"));
        auto toggle = button(ctx, mk(row.ent(), 3),
            ComponentConfig{}
                .with_label(on ? "On" : "Off")
                .with_size(ComponentSize{pixels(58), pixels(26)})
                .with_custom_background(on ? theme::button_primary() : theme::button_secondary())
                .with_custom_hover_bg(on ? theme::button_primary() : theme::button_hover_on(theme::panel_bg_2()))
                .with_custom_text_color(on ? theme::on_accent() : theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_debug_name("settings_capture_switch"));
        hanabi::a11y::set_name(toggle.ent(), std::string("Screenshot to composer shortcut ") + (on ? "on" : "off"));
        if (toggle) {
            Settings::get().set_capture_hotkey_enabled(!on);
            native_capture_hotkey_set(!on);
        }
        div(ctx, mk(parent, id++),
            ComponentConfig{}
                .with_label(on ? "Photographs the window in front, from any app, into the composer. Held while the "
                                 "app is in the background."
                               : "Off \xe2\x80\x94 turn on to photograph the window in front into the composer, from "
                                 "any app.")
                .with_size(ComponentSize{pixels(content_w()), pixels(16)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("settings_capture_note"));
    }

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

    void render_shortcut_rows(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app) {
        capture_shortcut_recording(app);
        help_line(ctx, parent, 19999,
                  "Each switch turns one command's chord off without touching "
                  "the command, and each recorder takes a new chord when you "
                  "press it. Recording the keys a command ships with resets it.",
                  "settings_shortcuts_explanation");
        int id = 20000;
        // Read off the menu and filed by purpose, so a new menu item lands
        // here, in the palette and in the cheat sheet in the same edit.
        // System conventions hide by selector; their chords stay reserved.
        for (const auto purpose : hanabi::menu_catalog::kPurposes) {
        group_label(ctx, parent, id++, std::string(purpose),
                    "settings_shortcut_group_" + slug(std::string(purpose)));
        for (const auto command : hanabi::menu_catalog::commands_for(purpose)) {
            const auto& item = hanabi::shortcuts::definition(command);
            auto row = div(ctx, mk(parent, id++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(content_w()), pixels(30)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name(std::string("settings_chord_row_") +
                                     std::string(item.key)));
            const bool on = Settings::get().get_shortcut_enabled(item.command);
            const bool armed =
                app.shortcutRecording == static_cast<int>(item.command);

            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(std::string(item.title))
                    .with_size(ComponentSize{pixels(content_w() - 190.0f),
                                             pixels(22)})
                    .with_transparent_bg()
                    .with_custom_text_color(on ? theme::text_primary()
                                               : theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name(std::string("settings_chord_label_") +
                                     std::string(item.key)));

            const std::string chord =
                armed ? "Press shortcut..."
                      : hanabi::shortcuts::display(
                            Settings::get().get_shortcut(item.command));
            const bool caps =
                on && !armed && !hanabi::keycaps::split(chord).empty();
            auto recorder = button(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_label(caps ? "" : on ? chord : "Off")
                    .with_size(ComponentSize{pixels(110), pixels(26)})
                    .with_margin(Margin{.right = pixels(8)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_padding(Padding{.left = pixels(6)})
                    .with_custom_background(armed ? theme::selected_bg()
                                                  : theme::panel_bg_2())
                    .with_custom_hover_bg(
                        theme::hover_over(theme::panel_bg_2()))
                    .with_border(armed ? theme::accent() : theme::border(),
                                 pixels(1.0f))
                    .with_custom_text_color(on ? theme::text_secondary()
                                               : theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_corner_radius(hanabi::surface::kControlCorner)
                    .with_debug_name(std::string("settings_chord_record_") +
                                     std::string(item.key)));
            if (caps)
                keycap_row::render(ctx, recorder.ent(), 1, chord,
                                   std::string("settings_chord_keys_") +
                                       std::string(item.key),
                                   true);
            if (recorder && on) {
                app.shortcutRecording = static_cast<int>(item.command);
                app.triageRecording = -1;
                app.globalRecording = -1;
                app.shortcutMessage.clear();
                ctx.set_focus(recorder.ent().id);
            }

            auto toggle = button(ctx, mk(row.ent(), 3),
                ComponentConfig{}
                    .with_label(on ? "On" : "Off")
                    .with_size(ComponentSize{pixels(58), pixels(26)})
                    .with_custom_background(on ? theme::button_primary()
                                               : theme::button_secondary())
                    .with_custom_hover_bg(on ? theme::button_primary()
                                             : theme::button_hover_on(theme::panel_bg_2()))
                    .with_custom_text_color(on ? theme::on_accent()
                                               : theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(hanabi::surface::kControlCorner)
                    .with_debug_name(std::string("settings_chord_switch_") +
                                     std::string(item.key)));
            hanabi::a11y::set_name(toggle.ent(),
                                   std::string(item.title) + " shortcut " +
                                       (on ? "on" : "off"));
            if (toggle) {
                Settings::get().set_shortcut_enabled(item.command, !on);
                if (armed) app.shortcutRecording = -1;
            }

            if (!app.shortcutMessage.empty() && armed) {
                div(ctx, mk(parent, id++),
                    ComponentConfig{}
                        .with_label(app.shortcutMessage)
                        .with_size(ComponentSize{pixels(content_w()),
                                                 pixels(16)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::tag_blocked_fg())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_roundness(0.0f)
                        .with_debug_name(
                            std::string("settings_chord_refusal_") +
                            std::string(item.key)));
            } else if (Settings::get().get_shortcut(item.command) != item.shortcut || !on) {
                auto reset = button(ctx, mk(parent, id++),
                    ComponentConfig{}
                        .with_label("Reset " + std::string(item.title) + " to " +
                                    hanabi::shortcuts::display(item.shortcut))
                        .with_size(ComponentSize{pixels(content_w()), pixels(20)})
                        .with_transparent_bg()
                        .with_custom_hover_bg(theme::hover_bg())
                        .with_custom_text_color(theme::text_faint())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_roundness(0.0f)
                        .with_debug_name(std::string("settings_chord_reset_") +
                                         std::string(item.key)));
                if (reset) {
                    Settings::get().set_shortcut_enabled(item.command, true);
                    if (!item.shortcut.empty())
                        (void)Settings::get().set_shortcut(item.command, item.shortcut);
                    else
                        Settings::get().clear_shortcut(item.command);
                }
            }
        }
        }
    }

    // Triage, per command. A recorder takes one key, then waits a second
    // for a second one: two keys make a sequence, one key and a pause make a
    // plain binding, and Escape cancels either way.
    void capture_triage_recording(AppComponent& app, float dt) {
        if (app.triageRecording < 0) return;
        const auto commit = [&](const hanabi::triage::Binding& candidate) {
            const auto command = static_cast<hanabi::triage::Command>(app.triageRecording);
            std::vector<hanabi::triage::Held> held;
            for (const auto& menu : hanabi::menu_catalog::menus())
                for (const auto& entry : menu.items) {
                    if (entry.kind == hanabi::menu_catalog::Item::Kind::Command) {
                        const auto bound = Settings::get().get_shortcut(entry.command);
                        if (!bound.empty() && Settings::get().get_shortcut_enabled(entry.command))
                            held.push_back({hanabi::shortcuts::serialize(bound),
                                            std::string(hanabi::shortcuts::definition(entry.command).title)});
                    } else if (entry.kind == hanabi::menu_catalog::Item::Kind::System &&
                               !entry.chord.empty()) {
                        held.push_back({hanabi::shortcuts::serialize(entry.chord),
                                        hanabi::menu_catalog::title_of(entry)});
                    }
                }
            for (const auto& g : hanabi::globals::kDefinitions)
                if (Settings::get().get_global_enabled(g.slot))
                    held.push_back({hanabi::shortcuts::serialize(
                                        Settings::get().get_global_shortcut(g.slot)),
                                    std::string(g.title)});
            const auto check = hanabi::triage::validate(
                command, candidate,
                [](hanabi::triage::Command c) {
                    return hanabi::triage::parse_binding(Settings::get().get_triage_binding(
                        std::string(hanabi::triage::definition(c).key)));
                },
                held);
            app.triageRecordingFirst.clear();
            if (!check.ok) {
                app.triageMessage = check.explanation;
                return;
            }
            Settings::get().set_triage_binding(
                std::string(hanabi::triage::definition(command).key),
                hanabi::triage::serialize_binding(candidate));
            app.triageMessage.clear();
            app.triageRecording = -1;
        };
        const std::string key = hanabi::keys::triage_token_pressed();
        if (key.empty()) {
            if (!app.triageRecordingFirst.empty()) {
                app.triageRecordingWait += dt;
                if (app.triageRecordingWait > 1.0f)
                    commit(hanabi::triage::Binding{app.triageRecordingFirst, ""});
            }
            return;
        }
        if (app.triageRecordingFirst.empty()) {
            app.triageRecordingFirst = key;
            app.triageRecordingWait = 0.0f;
            app.triageMessage.clear();
        } else {
            commit(hanabi::triage::Binding{app.triageRecordingFirst, key});
        }
    }

    void render_triage_rows(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float dt) {
        capture_triage_recording(app, dt);
        int id = 30000;
        group_label(ctx, parent, id++, "Inbox triage", "settings_triage_group");
        help_line(ctx, parent, id++,
                  "Plain letters over the thread list. Every command ships off "
                  "by itself; switch on the ones you want, and record one key "
                  "or two for a sequence.",
                  "settings_triage_explanation");
        for (const auto& item : hanabi::triage::kDefinitions) {
            const bool on = Settings::get().get_triage_enabled(std::string(item.key));
            const bool armed = app.triageRecording == static_cast<int>(item.command);
            auto row = div(ctx, mk(parent, id++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(content_w()), pixels(30)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name(std::string("settings_triage_row_") + std::string(item.key)));
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(std::string(item.label))
                    .with_size(ComponentSize{pixels(content_w() - 220.0f), pixels(22)})
                    .with_transparent_bg()
                    .with_custom_text_color(on ? theme::text_primary() : theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name(std::string("settings_triage_label_") + std::string(item.key)));
            const std::string binding = hanabi::triage::display(hanabi::triage::parse_binding(
                Settings::get().get_triage_binding(std::string(item.key))));
            auto recorder = button(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_label(armed ? (app.triageRecordingFirst.empty()
                                             ? std::string("Press a key...")
                                             : hanabi::triage::display_token(app.triageRecordingFirst) + " then...")
                                      : on ? binding : "Off")
                    .with_size(ComponentSize{pixels(140), pixels(26)})
                    .with_margin(Margin{.right = pixels(8)})
                    .with_custom_background(armed ? theme::selected_bg() : theme::panel_bg_2())
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                    .with_border(armed ? theme::accent() : theme::border(), pixels(1.0f))
                    .with_custom_text_color(on ? theme::text_secondary() : theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_corner_radius(hanabi::surface::kControlCorner)
                    .with_debug_name(std::string("settings_triage_record_") + std::string(item.key)));
            if (recorder && on) {
                app.triageRecording = static_cast<int>(item.command);
                app.triageRecordingFirst.clear();
                app.shortcutRecording = -1;
                app.globalRecording = -1;
                app.triageMessage.clear();
                ctx.set_focus(recorder.ent().id);
            }
            auto toggle = button(ctx, mk(row.ent(), 3),
                ComponentConfig{}
                    .with_label(on ? "On" : "Off")
                    .with_size(ComponentSize{pixels(58), pixels(26)})
                    .with_custom_background(on ? theme::button_primary() : theme::button_secondary())
                    .with_custom_hover_bg(on ? theme::button_primary()
                                             : theme::button_hover_on(theme::panel_bg_2()))
                    .with_custom_text_color(on ? theme::on_accent() : theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(hanabi::surface::kControlCorner)
                    .with_debug_name(std::string("settings_triage_switch_") + std::string(item.key)));
            hanabi::a11y::set_name(toggle.ent(),
                                   std::string(item.label) + " triage " + (on ? "on" : "off"));
            if (toggle) {
                Settings::get().set_triage_enabled(std::string(item.key), !on);
                if (armed) app.triageRecording = -1;
            }
            if (armed && !app.triageMessage.empty())
                div(ctx, mk(parent, id++),
                    ComponentConfig{}
                        .with_label(app.triageMessage)
                        .with_size(ComponentSize{pixels(content_w()), pixels(16)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::tag_blocked_fg())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_roundness(0.0f)
                        .with_debug_name(std::string("settings_triage_refusal_") +
                                         std::string(item.key)));
        }
    }

    void render_shortcut_reset(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app) {
        const bool clean = Settings::get().shortcuts_are_default();
        if (app.shortcutResetArmed && !clean) {
            div(ctx, mk(parent, 980),
                ComponentConfig{}
                    .with_label("Reset all keyboard shortcuts? Every command "
                                "goes back to the keys it ships with, and any "
                                "you switched off come back on. There is no "
                                "undo.")
                    .with_size(ComponentSize{pixels(content_w()), pixels(32)})
                    .with_margin(Margin{.top = pixels(8)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("settings_chord_reset_confirm"));
            auto buttons = div(ctx, mk(parent, 981),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(content_w()), pixels(28)})
                    .with_margin(Margin{.top = pixels(6)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("settings_chord_reset_buttons"));
            auto go = button(ctx, mk(buttons.ent(), 1),
                ComponentConfig{}
                    .with_label("Reset shortcuts")
                    .with_size(ComponentSize{pixels(140), pixels(26)})
                    .with_margin(Margin{.right = pixels(8)})
                    .with_custom_background(
                        hanabi::surface::destructive_surface())
                    .with_custom_hover_bg(theme::hover_over(
                        hanabi::surface::destructive_surface()))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(hanabi::surface::kControlCorner)
                    .with_debug_name("settings_chord_reset_go"));
            auto cancel = button(ctx, mk(buttons.ent(), 2),
                ComponentConfig{}
                    .with_label("Cancel")
                    .with_size(ComponentSize{pixels(90), pixels(26)})
                    .with_custom_background(theme::button_secondary())
                    .with_custom_hover_bg(theme::button_hover_on(theme::panel_bg_2()))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(hanabi::surface::kControlCorner)
                    .with_debug_name("settings_chord_reset_cancel"));
            if (go) {
                Settings::get().reset_shortcuts();
                apply_globals(app);
                app.shortcutResetArmed = false;
            }
            if (cancel) app.shortcutResetArmed = false;
            return;
        }
        app.shortcutResetArmed = false;
        auto reset = button(ctx, mk(parent, 982),
            ComponentConfig{}
                .with_label("Reset all to defaults")
                .with_size(ComponentSize{pixels(content_w()), pixels(26)})
                .with_margin(Margin{.top = pixels(10)})
                .with_disabled(clean)
                .with_custom_background(theme::panel_bg_2())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_border(theme::border(), pixels(1.0f))
                .with_custom_text_color(clean ? theme::text_faint()
                                              : theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_debug_name("settings_chord_reset"));
        if (reset && !clean) app.shortcutResetArmed = true;
    }

    void render_pane_extras(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, cat::Pane pane) {
        if (pane == cat::Pane::Shortcuts) {
            render_global_rows(ctx, parent, app);
            render_shortcut_rows(ctx, parent, app);
            render_triage_rows(ctx, parent, app, dt_);
            render_shortcut_reset(ctx, parent, app);
            render_shortcut_editor_row(ctx, parent, app);
            div(ctx, mk(parent, 940),
                ComponentConfig{}
                    .with_label("Standard editing and navigation chords are "
                                "the system's and cannot be rebound here.")
                    .with_size(ComponentSize{pixels(content_w()), pixels(34)})
                    .with_margin(Margin{.top = pixels(10)})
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
            ComponentConfig{}
                .with_label(text)
                .with_size(ComponentSize{percent(1.0f), pixels(kLabelH)})
                .with_margin(Margin{.top = pixels(kGroupGap),
                                    .bottom = pixels(kLabelPadB)})
                // Vertically center the label in its box so ascenders don't clip
                // against the box/scroll top edge (esp. the first group).
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name(dbg));
    }

    // A help paragraph under a row, in the secondary colour, wrapped by
    // measured words to the card's column (the reference's caption Text
    // under a control). One div per line so the layout knows the height.
    void help_line(UIContext<InputAction>& ctx, Entity& parent, int id,
                   const std::string& text, const std::string& dbg) {
        const float px = theme::type::MD;
        const float w = content_w();
        std::vector<std::string> lines;
        std::string cur, word;
        auto flush_word = [&]() {
            if (word.empty()) return;
            std::string trial = cur.empty() ? word : cur + " " + word;
            if (!cur.empty() && theme::text_px(trial.c_str(), px) > w) {
                lines.push_back(cur);
                cur = word;
            } else {
                cur = trial;
            }
            word.clear();
        };
        for (char c : text) {
            if (c == ' ') flush_word();
            else word.push_back(c);
        }
        flush_word();
        if (!cur.empty()) lines.push_back(cur);
        constexpr float kHelpLineH = 17.0f;
        auto block = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w),
                                         pixels(kHelpLineH * static_cast<float>(lines.size()))})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_margin(Margin{.top = pixels(4), .bottom = pixels(6)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(dbg));
        int k = 0;
        for (const std::string& ln : lines) {
            ++k;
            div(ctx, mk(block.ent(), k),
                ComponentConfig{}
                    .with_label(ln)
                    .with_size(ComponentSize{pixels(w), pixels(kHelpLineH)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(px)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name(dbg + "_" + std::to_string(k)));
        }
    }

    void row_name(UIContext<InputAction>& ctx, Entity& parent, int id,
                  const std::string& text, const std::string& dbg) {
        row_name_with(ctx, parent, id, text, std::string(), dbg);
    }

    // One settings row: the origin mark in its fixed 14 column, 8 of air,
    // the title at 12, and room kept on the right for the switch that
    // follows. Hanabi used to draw a small grey name with the origin spelled
    // out opposite it, then the control on a second line -- twice the height
    // of the reference's row, and the mark a reader scans for was a sentence
    // at the far edge. The help sentence stays its own row underneath.
    void row_name_with(UIContext<InputAction>& ctx, Entity& parent, int id,
                       const std::string& text, const std::string& suffix,
                       const std::string& dbg) {
        constexpr float kRowLineH = 30.0f;
        auto line = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kRowLineH)})
                .with_margin(Margin{.top = pixels(2), .bottom = pixels(2)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_custom_background(revealRow_ ? theme::hover_bg()
                                                   : theme::panel_bg_2())
                .with_corner_radius(6.0f)
                .with_debug_name(dbg + "_line"));
        const cat::Origin origin = rowOrigin_;
        auto mark = div(ctx, mk(line.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(14), pixels(14)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([origin](RectangleType rc) {
                    draw_origin_mark(rc, origin);
                })
                .with_debug_name(dbg + "_origin"));
        hanabi::a11y::set_name(mark.ent(), cat::origin_mark(origin));
        const bool revealed = revealRow_ && !text.empty();
        std::string shown = rowTitle_.empty() ? text : rowTitle_;
        shown += suffix;
        div(ctx, mk(line.ent(), 2),
            ComponentConfig{}
                .with_label(shown)
                .with_size(ComponentSize{
                    pixels(std::clamp(
                        std::ceil(theme::text_px(shown.c_str(), theme::type::MD)) + 12.0f,
                        60.0f, std::max(60.0f, content_w() - 22.0f - 48.0f))),
                    pixels(kRowLineH)})
                .with_margin(Margin{.left = pixels(8)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::MD)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_name"));
        (void)revealed;
        pendingRowLine_ = &line.ent();
        rowLine_ = &line.ent();
        pendingRowParent_ = &parent;
        pendingTitleEnd_ =
            22.0f + std::clamp(std::ceil(theme::text_px(shown.c_str(), theme::type::MD)) + 12.0f,
                               60.0f, std::max(60.0f, content_w() - 22.0f - 48.0f));
    }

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

    void render_theme_row(UIContext<InputAction>& ctx, Entity& parent,
                          AppComponent& app) {
        // Appearance group -> Theme. NOTE: client-local only (not an API
        // setting) — the web PUT /api/user/preferences has no theme field.
        row_name(ctx, parent, 2, "Theme", "settings_theme_label");

        auto row = div(ctx, mk(parent, 3),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_theme_row"));
        anchor_control(row.ent());

        // Full-width segmented control (V8: hug both edges, don't float centered).
        // afterhours has no flex-grow (gap #18) so size each segment from the
        // real content width (content_w() = kPanelW − both pads), minus the
        // inter-segment gaps, split N ways. No trailing margin so the group
        // spans exactly left-inset → right-inset.
        constexpr float kSegGap = 6.0f;
        const float content = content_w();
        const float segW = (content - kSegGap * 2.0f) / 3.0f;
        theme_choice(ctx, row.ent(), 1, "Light", "light", app, segW, true);
        theme_choice(ctx, row.ent(), 2, "Dark", "dark", app, segW, true);
        theme_choice(ctx, row.ent(), 3, "System", "system", app, segW, false);

        static const char* kThemeValues[3] = {"light", "dark", "system"};
        int cur = 0;
        for (int i = 0; i < 3; ++i)
            if (app.themeChoice == kThemeValues[i]) cur = i;
        if (const int stepped = activated_index(cur, 3); stepped >= 0)
            apply_theme(app, kThemeValues[stepped]);
    }

    // Appearance group -> Rotate theme. Off / 15m / 30m / 1h, sharing the theme
    // row's gutter math. Rotation is what the picker above could not do: leave
    // the sheet and the palette keeps moving on its own.
    // The row NAME carries which palette is up right now. Rotation moves the
    // theme while the sheet is open, and the picker above says which one only
    // in colour — which is not something a person glancing at the sheet can
    // read off, nor anything a test can assert.
    // The reference's Reading width section: Comfortable / Wide / Full width,
    // with the help line under it. The transcript and the composer both
    // centre on the chosen column (main_pane_system::read_column).
    // Appearance -> Station layout (kt-4m8b, the reference 834d2fafb283):
    // Classic keeps the single tab strip; Station adds the workspace bar and
    // the session-chip row above the tabs and remaps Cmd+1-9 to workspaces
    // (Alt+Cmd+1-9 keeps selecting tabs). This is the real switch point:
    // LayoutSystem grows tabStripHeight from this flag, TabBarSystem draws
    // the two rows only when it is on.
    void render_station_layout_row(UIContext<InputAction>& ctx, Entity& parent,
                                   AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 138, "Station layout", "settings_station_layout_label");
        const bool station = Settings::get().get_station_layout();
        real_segmented(ctx, parent, 139, {"Classic", "Station"}, station ? 1 : 0,
                       "settings_station_layout",
                       [](int idx) { Settings::get().set_station_layout(idx == 1); });
        help_line(ctx, parent, 143,
                  "Station shows named workspaces and every open chat as chips above "
                  "the tabs. Cmd+1-9 selects a workspace there; Alt+Cmd+1-9 still "
                  "selects a tab. Classic keeps Cmd+1-9 on tabs.",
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
        help_line(ctx, parent, 142,
                  "How wide a message may get before it wraps. Fit to pane grows the "
                  "column with the window, keeping a margin either side; Comfortable "
                  "is a fixed line length; Full width uses the whole pane. The "
                  "composer follows the same column.",
                  "settings_transcript_width_help");
    }

    void render_context_detail_row(UIContext<InputAction>& ctx, Entity& parent,
                                   AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 150, "Full context detail", "settings_context_detail_label");
        const bool on = Settings::get().get_context_detail();
        real_switch(ctx, parent, 151, on, "settings_context_detail",
                    [](bool v) { Settings::get().set_context_detail(v); });
        help_line(ctx, parent, 152,
                  "Off, the caption under the context meter says how full the window "
                  "is. On, it adds the lifetime totals, the cache split, the last call, "
                  "the last compaction and the sub-agent rollup, when the server "
                  "reports them.",
                  "settings_context_detail_help");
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
                  "On, a conversation you have not set a fold for starts with its tool, "
                  "thinking and delivery rows open. A fold you choose in a conversation "
                  "always wins over this default.",
                  "settings_disclosure_chips_help");
    }

    void render_theme_rotate_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app) {
        (void)app;
        const int secs = Settings::get().get_theme_rotate_secs();
        std::string name = "Rotate theme";
        std::string suffix;
        if (secs > 0) {
            suffix += "   \xc2\xb7   showing ";
            suffix += (theme::mode() == theme::Mode::Light) ? "Light" : "Dark";
        }
        row_name_with(ctx, parent, 150, name, suffix,
                      "settings_theme_rotate_label");

        auto row = div(ctx, mk(parent, 151),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_theme_rotate_row"));
        anchor_control(row.ent());

        constexpr float kSegGap = 6.0f;
        const float segW = (content_w() - kSegGap * 3.0f) / 4.0f;
        rotate_choice(ctx, row.ent(), 1, "Off", "off", 0, segW, true);
        rotate_choice(ctx, row.ent(), 2, "15m", "15m", 15 * 60, segW, true);
        rotate_choice(ctx, row.ent(), 3, "30m", "30m", 30 * 60, segW, true);
        rotate_choice(ctx, row.ent(), 4, "1h", "1h", 60 * 60, segW, false);

        static const int kRotateSecs[4] = {0, 15 * 60, 30 * 60, 60 * 60};
        int curIdx = 0;
        for (int i = 0; i < 4; ++i)
            if (kRotateSecs[i] == secs) curIdx = i;
        if (const int stepped = activated_index(curIdx, 4); stepped >= 0) {
            Settings::get().set_theme_rotate_secs(kRotateSecs[stepped]);
            theme_rotation::restart();
        }
    }

    // One segmented rotation-interval button. "Off" is the 0 case, so an
    // interval and an enabled flag can never contradict each other.
    void rotate_choice(UIContext<InputAction>& ctx, Entity& parent, int id,
                       const std::string& label, const std::string& dbg,
                       int secs, float segW, bool trailingGap) {
        const int current = Settings::get().get_theme_rotate_secs();
        // Any interval the sheet cannot express (a test's two seconds) still has
        // to light SOMETHING other than Off, or the sheet would claim rotation
        // is off while the theme is visibly moving.
        const bool selected = secs == 0 ? current <= 0
                              : current == secs ||
                                    (current > 0 && current < 15 * 60 &&
                                     secs == 15 * 60);
        auto btn = button(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(segW), pixels(kSegBtnH)})
                .with_margin(Margin{.right = pixels(trailingGap ? 6.0f : 0.0f)})
                .with_custom_background(selected ? theme::button_primary()
                                                 : theme::button_secondary())
                .with_custom_hover_bg(selected ? theme::button_primary()
                                               : theme::button_hover_on(theme::panel_bg_2()))
                .with_custom_text_color(selected ? theme::on_accent()
                                                 : theme::text_primary())
                .with_font_size(theme::type::MD)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.35f)
                .with_debug_name("settings_theme_rotate_" + dbg));
        if (btn) {
            Settings::get().set_theme_rotate_secs(secs);
            // A fresh interval starts now, not part-way through the old one.
            theme_rotation::restart();
        }
    }

    void render_font_row(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 6, "App font", "settings_font_label");

        auto row = div(ctx, mk(parent, 7),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_font_row"));
        anchor_control(row.ent());

        const auto& options = hanabi::fonts::families();
        constexpr float kSegGap = 6.0f;
        const float segW = (content_w() - kSegGap *
            static_cast<float>(options.size() > 0 ? options.size() - 1 : 0)) /
            static_cast<float>(std::max<std::size_t>(options.size(), 1));
        for (std::size_t i = 0; i < options.size(); ++i) {
            const auto& option = options[i];
            font_choice_btn(ctx, row.ent(), static_cast<int>(i) + 1,
                            option.label, option.key, segW,
                            i + 1 < options.size());
        }

        const std::string activeFamily = hanabi::fonts::effective_family(
            Settings::get().get_font_choice());
        int curFont = 0;
        for (std::size_t i = 0; i < options.size(); ++i)
            if (options[i].key == activeFamily) curFont = static_cast<int>(i);
        if (const int stepped =
                activated_index(curFont, static_cast<int>(options.size()));
            stepped >= 0)
            pick_font(options[static_cast<std::size_t>(stepped)].key);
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
        row_name(ctx, parent, 8, "Emphasis", "settings_font_weight_label");

        auto row = div(ctx, mk(parent, 9),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_font_weight_row"));
        anchor_control(row.ent());

        const std::string family = hanabi::fonts::effective_family(
            Settings::get().get_font_choice());
        const std::size_t availableCount = available_font_weight_count();
        constexpr float kSegGap = 6.0f;
        const float segW = (content_w() - kSegGap *
            static_cast<float>(availableCount > 0 ? availableCount - 1 : 0)) /
            static_cast<float>(std::max<std::size_t>(availableCount, 1));
        std::size_t shown = 0;
        for (const auto& option : hanabi::fonts::weights()) {
            if (!hanabi::fonts::weight_available(family, option.key)) continue;
            const std::size_t index = shown++;
            font_weight_btn(ctx, row.ent(), static_cast<int>(index) + 1,
                            option.label, option.key, segW,
                            index + 1 < availableCount);
        }

        std::vector<std::string> weightKeys;
        for (const auto& option : hanabi::fonts::weights())
            if (hanabi::fonts::weight_available(family, option.key))
                weightKeys.push_back(option.key);
        const std::string activeWeight =
            hanabi::fonts::effective_weight(family,
                                            Settings::get().get_font_weight());
        int curWeight = 0;
        for (std::size_t i = 0; i < weightKeys.size(); ++i)
            if (weightKeys[i] == activeWeight) curWeight = static_cast<int>(i);
        if (const int stepped =
                activated_index(curWeight, static_cast<int>(weightKeys.size()));
            stepped >= 0) {
            Settings::get().set_font_weight(
                weightKeys[static_cast<std::size_t>(stepped)]);
            queue_font_apply();
        }
    }

    static void pick_font(const std::string& value) {
        auto& settings = Settings::get();
        settings.set_font_choice(value);
        if (!hanabi::fonts::weight_available(value, settings.get_font_weight()))
            settings.set_font_weight("regular");
        queue_font_apply();
    }

    void font_choice_btn(UIContext<InputAction>& ctx, Entity& parent, int id,
                         const std::string& label, const std::string& value,
                         float segW, bool trailingGap) {
        const bool selected =
            hanabi::fonts::effective_family(Settings::get().get_font_choice()) ==
            value;
        auto btn = button(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(segW), pixels(kSegBtnH)})
                .with_margin(Margin{.right = pixels(trailingGap ? 6.0f : 0.0f)})
                .with_custom_background(selected ? theme::button_primary()
                                                 : theme::button_secondary())
                .with_custom_hover_bg(selected ? theme::button_primary()
                                               : theme::button_hover_on(theme::panel_bg_2()))
                .with_custom_text_color(selected ? theme::on_accent()
                                                 : theme::text_primary())
                .with_font_size(theme::type::MD)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.35f)
                .with_debug_name("settings_font_" + value));
        if (!btn) return;
        pick_font(value);
    }

    void font_weight_btn(UIContext<InputAction>& ctx, Entity& parent, int id,
                         const std::string& label, const std::string& value,
                         float segW, bool trailingGap) {
        const std::string family = hanabi::fonts::effective_family(
            Settings::get().get_font_choice());
        const bool selected = hanabi::fonts::effective_weight(
                                  family, Settings::get().get_font_weight()) ==
                              value;
        auto btn = button(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(segW), pixels(kSegBtnH)})
                .with_margin(Margin{.right = pixels(trailingGap ? 6.0f : 0.0f)})
                .with_custom_background(selected ? theme::button_primary()
                                                 : theme::button_secondary())
                .with_custom_hover_bg(selected ? theme::button_primary()
                                               : theme::button_hover_on(theme::panel_bg_2()))
                .with_custom_text_color(selected ? theme::on_accent()
                                                 : theme::text_primary())
                .with_font_size(theme::type::MD)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.35f)
                .with_debug_name("settings_font_weight_" + value));
        if (!btn) return;
        Settings::get().set_font_weight(value);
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
        hanabi::fonts::apply(fontMgr, Settings::get().get_font_choice(),
                             Settings::get().get_font_weight());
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
                          AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 20, "On-disk cache", "settings_cache_label");

        auto row = div(ctx, mk(parent, 21),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kCacheRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::SpaceBetween)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_cache_row"));
        anchor_control(row.ent());

        const std::uint64_t bytes = disk_usage_bytes();
        std::string usage = human_bytes(bytes) + " on disk";
        if (app.cacheWipeReported)
            usage += " · " + human_bytes(app.cacheWipeReclaimedBytes) +
                     " reclaimed";
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(usage)
                .with_size(ComponentSize{children(), pixels(20)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("settings_cache_usage"));

        auto clear = button(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label("Clear")
                .with_size(ComponentSize{pixels(104), pixels(28)})
                .with_custom_background(theme::button_secondary())
                .with_custom_hover_bg(theme::hover_over(theme::button_secondary()))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.35f)
                .with_debug_name("settings_cache_clear"));
        if (clear || rowActivate_) {
            app.clear_transcript_cache();
            const auto result = api::disk_cache::wipe_all_report();
            app.cacheWipeReclaimedBytes = result.bytes_reclaimed;
            app.cacheWipeReported = true;
            invalidate_disk_usage();
        }
    }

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
                           AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 60, "Export", "settings_data_label");
        auto row = div(ctx, mk(parent, 61),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kExportRowH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_export_row"));
        anchor_control(row.ent());

        static int s_exported = -1;  // -1 = not yet; >=0 = last export count
        const std::string dest = export_destination();
        std::string left = "Export threads to " + tilde(dest);
        if (s_exported >= 0) {
            const api::disk_cache::ExportTally tally = api::disk_cache::last_export_tally();
            left = "Exported " + std::to_string(s_exported) + " threads to " +
                   tilde(dest) + " (Markdown + JSON/JSONL for " +
                   std::to_string(tally.structured) + ")";
            if (tally.refused_seq > 0)
                left += "; " + std::to_string(tally.refused_seq) +
                        " with a sequence that runs backwards, Markdown only";
            if (tally.incomplete > 0)
                left += "; " + std::to_string(tally.incomplete) +
                        " marked incomplete";
        }
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(left)
                .with_size(ComponentSize{percent(1.0f), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("settings_export_usage"));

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
                .with_debug_name("settings_export_buttons"));

        auto choose = button(ctx, mk(buttons.ent(), 1),
            ComponentConfig{}
                .with_label("Choose\xe2\x80\xa6")
                .with_size(ComponentSize{pixels(84), pixels(28)})
                .with_margin(Margin{.right = pixels(8)})
                .with_custom_background(theme::button_secondary())
                .with_custom_hover_bg(theme::hover_over(theme::button_secondary()))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.35f)
                .with_debug_name("settings_export_choose"));
        if (choose) {
            std::string picked;
            if (ask_for_directory(&picked)) {
                Settings::get().set_export_dir(picked);
                s_exported = -1;  // a new destination has exported nothing yet
            }
        }

        auto exp = button(ctx, mk(buttons.ent(), 2),
            ComponentConfig{}
                .with_label("Export all")
                .with_size(ComponentSize{pixels(104), pixels(28)})
                .with_custom_background(theme::button_secondary())
                .with_custom_hover_bg(theme::hover_over(theme::button_secondary()))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.35f)
                .with_debug_name("settings_export_btn"));
        if (exp || rowActivate_)
            s_exported = api::disk_cache::export_all_markdown(dest);
    }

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
                .with_custom_background(theme::button_secondary())
                .with_custom_hover_bg(theme::hover_over(theme::button_secondary()))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.35f)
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
            ? "Your preferences as one file: theme, fonts, notifications, shortcuts, per-thread colours "
              "and sounds. Not your tabs, read marks or window."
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

    void render_import_prefs_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app) {
        std::string& note = transfer_note();
        std::string& pending = pending_import_path();
        const std::string line = note.empty()
            ? "Choose a file this app exported; you see what it carries before anything changes."
            : note;
        Entity& buttons = transfer_row(ctx, parent, 64, "Import settings from another Mac",
                                       "settings_import_prefs", line, "settings_import_prefs_line",
                                       "settings_import_prefs_row");
        if (!pending.empty()) {
            int at = 0;
            for (const std::string& change : pending_import_changes()) {
                if (at == 14) {
                    readout_line(ctx, parent, 690 + at,
                                 "and " +
                                     std::to_string(pending_import_changes().size() - 14) +
                                     " more, all of them in the file",
                                 "settings_import_changes_more", false);
                    break;
                }
                readout_line(ctx, parent, 690 + at, change,
                             "settings_import_change_" + std::to_string(at), false);
                ++at;
            }
            bool cancel = false, apply = false;
            transfer_button(ctx, buttons, 1, "Cancel", 84, "settings_import_prefs_cancel",
                            Margin{.right = pixels(8)}, cancel);
            transfer_button(ctx, buttons, 2, "Apply", 84, "settings_import_prefs_apply", Margin{}, apply);
            if (cancel) {
                pending.clear();
                pending_import_changes().clear();
                note.clear();
            }
            if (apply) {
                note = import_settings_file(app, pending);
                pending.clear();
                pending_import_changes().clear();
            }
            return;
        }
        bool choose = false;
        transfer_button(ctx, buttons, 1, "Import\xe2\x80\xa6", 92, "settings_import_prefs_btn", Margin{},
                        choose);
        if (Settings::get().has_import_undo()) {
            bool undo = false;
            transfer_button(ctx, buttons, 2, "Undo import", 104,
                            "settings_import_undo", Margin{.left = pixels(8)}, undo);
            if (undo) {
                const std::string why = Settings::get().undo_import();
                if (!why.empty()) {
                    note = "Not undone: " + why;
                } else {
                    reapply_imported(app);
                    note = "Back to the settings this Mac had before that import.";
                }
            }
        }
        if (choose || rowActivate_) {
            std::string picked;
            if (ask_for_file(&picked)) {
                const Settings::ImportPreview p = Settings::get().import_preview(picked);
                if (!p.error.empty()) {
                    note = "Not imported: " + p.error;
                } else {
                    pending = picked;
                    pending_import_changes() = p.changes;
                    note = p.changes.empty()
                               ? "That file says what this Mac already says."
                               : std::to_string(p.replacing) + " to replace, " +
                                     std::to_string(p.changes.size() -
                                                    static_cast<size_t>(p.replacing)) +
                                     " to add, from " + tilde(picked) +
                                     ". Applying keeps a copy you can undo to.";
                }
            }
        }
    }

    static std::string export_settings_file(const std::string& dir) {
        const std::string path = hanabi::settings_transfer::export_path(dir);
        return Settings::get().export_to(path) ? "Exported to " + tilde(path)
                                               : "Could not write " + tilde(path);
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
        row_name(ctx, parent, 40, "Cache limit", "settings_cache_limit_label");

        auto row = div(ctx, mk(parent, 41),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kLimitRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_cache_limit_row"));
        anchor_control(row.ent());

        div(ctx, mk(parent, 42),
            ComponentConfig{}
                .with_label("The cap covers cached conversations. Your "
                            "settings, exports and logs are not counted and "
                            "are never trimmed.")
                .with_size(ComponentSize{pixels(content_w()), pixels(15)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("settings_cache_scope"));
        const std::uint64_t current = Settings::get().get_cache_cap_bytes();
        // Full-width 4-segment control (V8: hug both edges). Size from the real
        // content width (content_w()) minus 3 inter-segment gaps; no trailing
        // margin so the group spans exactly left-inset → right-inset.
        constexpr float kSegGap = 4.0f;
        const float segW = (content_w() - kSegGap * 3.0f) / 4.0f;
        int idx = 1;
        for (int i = 0; i < 4; ++i) {
            const auto& opt = kCapOptions[i];
            const bool selected = (opt.bytes == current);
            const bool last = (i == 3);
            auto btn = button(ctx, mk(row.ent(), idx++),
                ComponentConfig{}
                    .with_label(opt.label)
                    .with_size(ComponentSize{pixels(segW), pixels(30)})
                    .with_margin(Margin{.right = pixels(last ? 0.0f : kSegGap)})
                    .with_custom_background(selected ? theme::button_primary()
                                                     : theme::button_secondary())
                    .with_custom_hover_bg(selected ? theme::button_primary()
                                                   : theme::button_hover_on(theme::panel_bg_2()))
                    .with_custom_text_color(selected ? theme::on_accent()
                                                     : theme::text_primary())
                    .with_font_size(theme::type::MD)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.35f)
                    .with_debug_name(std::string("settings_cache_limit_") +
                                     std::to_string(i)));
            if (btn) apply_cache_cap(opt.bytes);
        }
        int curCap = 1;
        for (int i = 0; i < 4; ++i)
            if (kCapOptions[i].bytes == current) curCap = i;
        if (const int stepped = activated_index(curCap, 4); stepped >= 0)
            apply_cache_cap(kCapOptions[stepped].bytes);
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
                        int selectedIdx, const std::string& dbg, Fn onPick) {
        constexpr float kSegPadX = 12.0f;
        constexpr float kSegH = hanabi::control::kComfortableHitTarget;
        constexpr float kGroupPad = 2.0f;
        const int n = static_cast<int>(labels.size());
        float groupW = kGroupPad * 2.0f;
        std::vector<float> widths;
        widths.reserve(static_cast<size_t>(n));
        for (const std::string& l : labels) {
            const float w = std::ceil(theme::text_px(l.c_str(), theme::type::SM)) +
                            kSegPadX * 2.0f;
            widths.push_back(w);
            groupW += w;
        }
        // A picker sits beside its title when it fits there, the way a
        // grouped form draws one. A group too wide for the line keeps its
        // own, rather than squeezing the title into an ellipsis.
        const bool beside = pendingRowLine_ != nullptr &&
                            pendingRowParent_ == &parent &&
                            pendingTitleEnd_ + 16.0f + groupW <= content_w();
        Entity& host = beside ? *pendingRowLine_ : parent;
        auto rowCfg =
            ComponentConfig{}
                .with_size(ComponentSize{pixels(beside ? groupW : content_w()),
                                         pixels(kThemeRowH)})
                .with_margin(Margin{.left = pixels(
                    beside ? content_w() - pendingTitleEnd_ - groupW : 0.0f)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_row");
        pendingRowLine_ = nullptr;
        auto row = div(ctx, mk(host, beside ? 3 : baseId), rowCfg);
        anchor_control(row.ent());
        // The whole group is one hit-target-tall control; segments inside.
        auto group = div(ctx, mk(row.ent(), 90),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(groupW), pixels(kSegH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(kGroupPad), .left = pixels(kGroupPad)})
                .with_custom_background(theme::panel_bg_2())
                .with_corner_radius(7.0f)
                .with_debug_name(dbg + "_group"));
        for (int i = 0; i < n; ++i) {
            const bool sel = (i == selectedIdx);
            auto btn = button(ctx, mk(group.ent(), i + 1),
                ComponentConfig{}
                    .with_label(labels[static_cast<size_t>(i)])
                    .with_size(ComponentSize{pixels(widths[static_cast<size_t>(i)]),
                                             pixels(kSegH)})
                    .with_custom_background(sel ? theme::button_primary()
                                                : theme::panel_bg_2())
                    .with_custom_hover_bg(sel ? theme::button_primary() : theme::button_hover_on(theme::panel_bg_2()))
                    .with_custom_text_color(sel ? theme::on_accent()
                                                : theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(5.0f)
                    .with_debug_name(dbg + "_" + std::to_string(i)));
            if (btn) onPick(i);
        }
        const int stepped = activated_index(selectedIdx, n);
        if (stepped >= 0) onPick(stepped);
    }

    // ── Behavior group ─────────────────────────────────────────────────────
    // Yap level / verbosity (0 = No yapping, 1 = A little, 2 = Full). WIRED:
    // reads Settings::get_yap_level(), writes on click (auto-persists locally +
    // marks the sync-dirty flag so the loader pushes it to the backend). Maps
    // onto the web preferences yapLevel field.
    // A BOOLEAN is a switch, not a pair of buttons. The reference draws every
    // on/off setting as a switch at the right of its row (captured at
    // bffecaf6); hanabi drew "Off" / "On" as a two-button segmented control
    // filling the row's right half, which reads as a choice between two named
    // options rather than a thing that is on or off. This is the library's
    // own toggle_switch -- ONE control: a click anywhere on the track or
    // knob toggles, keyboard activation toggles, and it carries one checked
    // state -- sized to the row's right edge. Its debug name is `dbg` (the
    // row is `dbg_row`); the old `_0` / `_1` halves are gone, because two
    // targets that set false and true independently are a segmented control
    // painted as a switch.
    template <typename Fn>
    void real_switch(UIContext<InputAction>& ctx, Entity& parent, int baseId,
                     bool on, const std::string& dbg, Fn onSet) {
        // Beside its title when the title line is still waiting for it, the
        // way a grouped form draws a toggle; on its own line otherwise.
        Entity& host = pendingRowLine_ != nullptr && pendingRowParent_ == &parent
                           ? *pendingRowLine_
                           : parent;
        const bool beside = &host != &parent;
        pendingRowLine_ = nullptr;
        auto row = div(ctx, mk(host, beside ? 3 : baseId),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(beside ? 52.0f : content_w()),
                                         pixels(kThemeRowH)})
                .with_margin(Margin{.left = pixels(
                    beside ? content_w() - pendingTitleEnd_ - 52.0f : 0.0f)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_row"));
        // No anchor_control on the ROW: that would give a listener-less
        // wrapper a no-op click, a "control" that says nothing and does
        // nothing. The TRACK is the pressable, so the track is the focus
        // anchor (set once it exists, below).
        // The SETTING is the truth; the widget only draws it. toggle_switch
        // seeds its HasToggleSwitchState from `value` once, on creation, and
        // after that treats `value` as an OUTPUT -- so a change that did not
        // come from a track press (Space/Enter through activated_index, a
        // settings reload, reset to defaults) would leave the widget's state
        // stale: the knob on the wrong side, and the next click flipping the
        // stale state to the CURRENT value, which reads as a dead click.
        // Resync BEFORE the call: HandleClicks has already set the track's
        // `down` for this frame, and toggle_switch reads it inside the call,
        // so a press cannot be erased by this -- it flips FROM the setting's
        // value, which is what a switch does. (After the call would undo the
        // press before `res` is acted on.) animation_progress goes with it
        // so the knob does not slide in from a stale side on a reload.
        // afterhours_gaps.md #H2 records the library shape this works around.
        auto ep = mk(row.ent(), 1);
        {
            auto [sw, ignored] = afterhours::ui::imm::deref(ep);
            (void)ignored;
            if (sw.has<afterhours::ui::HasToggleSwitchState>()) {
                auto& st = sw.get<afterhours::ui::HasToggleSwitchState>();
                if (st.on != on) {
                    st.on = on;
                    st.animation_progress = on ? 1.0f : 0.0f;
                }
            }
        }
        bool value = on;
        auto res = afterhours::ui::imm::toggle_switch(
            ctx, ep, value,
            ComponentConfig{}
                .with_size(ComponentSize{pixels(52.0f), pixels(28.0f)})
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_debug_name(dbg));
        // The accessible name, role and state go on the TRACK -- the child
        // that carries the click listener -- not on the wrapper row the
        // library hands back: the screen-reader press path refuses an
        // entity with no listener, so naming the wrapper made "On"/"Off"
        // announce and do nothing. Checkbox is the role a two-state control
        // has; the name carries the state until the bridge grows a checked
        // attribute.
        if (res.ent().has<afterhours::ui::UIComponent>()) {
            for (afterhours::EntityID cid :
                 res.ent().get<afterhours::ui::UIComponent>().children) {
                auto child = afterhours::EntityHelper::getEntityForID(cid);
                if (child.valid() &&
                    child->has<afterhours::ui::HasClickListener>()) {
                    hanabi::a11y::set_name(child.asE(),
                                           rowTitle_ + (value ? ", on" : ", off"),
                                           hanabi::a11y::Role::Checkbox);
                    if (rowFocused_) focusAnchor_ = cid;
                    // The library derives its own grey and always paints a
                    // white knob. Recolour the track and knob from the
                    // tokens: off is the corrected muted track, whose knob
                    // is black in the dark default.
                    if (child->has<afterhours::HasColor>())
                        child->get<afterhours::HasColor>().set(
                            value ? theme::accent_fill()
                                  : theme::switch_off_track());
                    if (child->has<afterhours::ui::UIComponent>())
                        for (afterhours::EntityID kid :
                             child->get<afterhours::ui::UIComponent>().children) {
                            auto knob = afterhours::EntityHelper::getEntityForID(kid);
                            if (knob.valid() && knob->has<afterhours::HasColor>())
                                knob->get<afterhours::HasColor>().set(
                                    value ? theme::on_accent()
                                          : theme::switch_off_knob());
                        }
                    // Named per setting, so a script (and a person reading
                    // a focus dump) can tell one switch's track from
                    // another's: every track the library makes is
                    // "toggle_track".
                    if (child->has<afterhours::ui::UIComponentDebug>())
                        child->get<afterhours::ui::UIComponentDebug>().set(
                            dbg + "_track");
                    break;
                }
            }
        }
        if (res) onSet(value);
        // Space / Enter on the focused row, the way every other settings
        // control activates from the keyboard. Exactly one of the two paths
        // fires in a frame: a press reports through `res`, a key through
        // `stepped`, and the resync above brings the widget along next frame.
        const int stepped = activated_index(on ? 1 : 0, 2);
        if (stepped >= 0 && !res) onSet(stepped == 1);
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

    // Memory backend: Traditional vs Hindsight. WIRED locally (persists +
    // syncs the choice as memoryBackend). Note: Hindsight is admin-gated
    // server-side, but the client-local preference is safe to store either way.
    void render_memory_backend_row(UIContext<InputAction>& ctx, Entity& parent,
                                   AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 120, "Memory backend", "settings_memory_label");
        const bool hind =
            (Settings::get().get_memory_backend() == "hindsight");
        real_segmented(ctx, parent, 121, {"Traditional", "Hindsight"},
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
        div(ctx, mk(parent, 502),
            ComponentConfig{}
                .with_label("Starts the next conversation; a running one keeps "
                            "the model it began on.")
                .with_size(ComponentSize{pixels(content_w()), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("settings_default_model_note"));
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
                        pixels(hanabi::control::kComfortableHitTarget)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("settings_slash_" + std::string(c.name)));
            if (i == 0) anchor_control(row.ent());
        }
        div(ctx, mk(parent, 565),
            ComponentConfig{}
                .with_label("Type a slash at the start of the composer to see "
                            "this list there.")
                .with_size(ComponentSize{pixels(content_w()), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("settings_slash_note"));
    }

    // Saved templates (ui/composer_templates.h): the list, each with Remove,
    // then a name and a text field and Save. A refused Save says why under
    // the fields and keeps what was typed.
    // Settings > Memory (the reference's 0.8.4): the viewer's personal memory
    // as a folder of files -- browse, open, edit, save, create. Requests go
    // through MemoryPage; MemorySystem runs them off the frame.
    void render_memory_files_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app) {
        MemoryPage& m = app.memory;
        const bool available = app.client && app.client->supports_memory();
        if (available && !m.listed && !m.busy() && m.error.empty() && !m.requestList) {
            m.requestList = true;
            m.requestListPath.clear();
        }
        const float w = content_w();
        const auto line = [&](int id, const std::string& words, theme::Color ink,
                              const std::string& dbg, float h = 20.0f) {
            div(ctx, mk(parent, id),
                ComponentConfig{}
                    .with_label(words)
                    .with_size(ComponentSize{pixels(w), pixels(h)})
                    .with_transparent_bg()
                    .with_custom_text_color(ink)
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name(dbg));
        };
        const auto small_button = [&](Entity& at, int id, const std::string& label,
                                      float bw, const std::string& dbg, bool enabled = true) {
            return button(ctx, mk(at, id),
                ComponentConfig{}
                    .with_label(label)
                    .with_size(ComponentSize{pixels(bw), pixels(26)})
                    .with_margin(Margin{.right = pixels(8)})
                    .with_transparent_bg()
                    .with_border(enabled ? theme::border_raised()
                                         : theme::border(), pixels(1.0f))
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                    .with_custom_text_color(enabled ? theme::text_primary()
                                                    : theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_corner_radius(6.0f)
                    .with_disabled(!enabled)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_debug_name(dbg));
        };
        row_name(ctx, parent, 700, "Memory files", "settings_memory_files_label");
        if (!available) {
            line(701, "This backend keeps no agent memory.", theme::text_faint(),
                 "settings_memory_unavailable");
            return;
        }
        const auto bar_row = [&](int id, const std::string& dbg) {
            return div(ctx, mk(parent, id),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(w), pixels(30)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name(dbg));
        };

        if (m.doc) {
            // ONE FILE: its name, the editor, Save / Discard, back to the list.
            auto bar = bar_row(702, "settings_memory_file_bar");
            if (small_button(bar.ent(), 1, "\xe2\x80\xb9 Files", 70, "settings_memory_back")) {
                if (m.dirty()) {
                    m.error = "Save or discard this edit first.";
                } else {
                    m.doc.reset();
                    m.draft.clear();
                    m.notice.clear();
                    m.error.clear();
                }
            }
            div(ctx, mk(bar.ent(), 2),
                ComponentConfig{}
                    .with_label((m.path.empty() ? std::string() : m.path + "/") + m.doc->key +
                                (m.dirty() ? "  \xc2\xb7  edited" : ""))
                    .with_size(ComponentSize{pixels(w - 80.0f), pixels(24)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("settings_memory_file_name"));
            auto box = div(ctx, mk(parent, 703),
                hanabi::surface::field(w, 11)
                    .with_size(ComponentSize{pixels(w), pixels(240)})
                    .with_border(theme::border_raised(), pixels(1.0f))
                    // The text area paints its own ground (afterhours_gaps.md
                    // #262): the box matches it and leaves room for its hairline.
                    .with_custom_background(theme::panel_bg())
                    .with_padding(Padding{.top = pixels(6), .right = pixels(8),
                                          .bottom = pixels(6), .left = pixels(8)})
                    .with_debug_name("settings_memory_editor_wrap"));
            // The pending edit verbs, applied before the widget builds --
            // the call every edged field and the composer already made.
            // Without it Cmd+V here queued a paste the next frame dropped.
            auto memoryEp = mk(box.ent(), 1);
            if (memoryEp.first.get().has<afterhours::text_input::HasTextAreaState>())
                edit_actions::apply_pending(
                    static_cast<int>(memoryEp.first.get().id),
                    memoryEp.first.get().get<afterhours::text_input::HasTextAreaState>(),
                    m.draft, edit_actions::app_clipboard());
            auto memoryField = afterhours::ui::imm::text_area(
                ctx, memoryEp, m.draft,
                ComponentConfig{}
                    .with_line_height(pixels(18.0f))
                    .with_max_lines(400)
                    .with_submit_on_enter(false)
                    .with_size(ComponentSize{percent(1.0f), percent(1.0f)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_disabled(m.doc->linked || m.doc->version.empty())
                    .with_debug_name("settings_memory_editor"));
            hanabi::ui::field_caret::align_text_area(memoryField.ent(), ctx.theme);
            auto actions = bar_row(704, "settings_memory_actions");
            if (small_button(actions.ent(), 1, m.busy() ? "Saving\xe2\x80\xa6" : "Save", 90,
                             "settings_memory_save", m.can_save()))
                m.requestSave = true;
            if (small_button(actions.ent(), 2, "Discard", 90, "settings_memory_discard",
                             m.dirty() && !m.busy())) {
                m.draft = m.doc->content;
                m.error.clear();
            }
        } else {
            // THE FOLDER: up, its folders, its files, and a new file.
            auto bar = bar_row(705, "settings_memory_folder_bar");
            if (!m.path.empty() &&
                small_button(bar.ent(), 1, "\xe2\x80\xb9 Up", 60, "settings_memory_up")) {
                m.requestList = true;
                m.requestListPath = api::memory::parent_of(m.path);
            }
            div(ctx, mk(bar.ent(), 2),
                ComponentConfig{}
                    .with_label(m.path.empty() ? std::string("Memory") : "Memory / " + m.path)
                    .with_size(ComponentSize{pixels(w - 70.0f), pixels(24)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("settings_memory_path"));
            int k = 0;
            const auto entry = [&](const std::string& label, const std::string& tail,
                                   const std::string& dbg) {
                auto r = button(ctx, mk(parent, 720 + k++),
                    hanabi::surface::option_row(w, 28.0f, false, 6)
                        .with_label(label + (tail.empty() ? "" : "   " + tail))
                        .with_custom_text_color(theme::text_primary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name(dbg));
                return static_cast<bool>(r);
            };
            for (const std::string& dir : m.folders)
                if (entry(api::memory::folder_name(dir) + "/", "", "settings_memory_folder_" +
                                                                       api::memory::folder_name(dir))) {
                    m.requestList = true;
                    m.requestListPath = dir;
                }
            for (const auto& f : m.files) {
                std::string tail;
                if (f.linked) tail = "linked";
                else if (f.bytes >= 0) tail = std::to_string(f.bytes) + " bytes";
                if (entry(f.key, tail, "settings_memory_file_" + f.key)) m.requestOpenKey = f.key;
            }
            if (m.listed && m.files.empty() && m.folders.empty())
                line(706, "No memory files here yet.", theme::text_faint(),
                     "settings_memory_empty");
            line(711, "New file name", theme::text_secondary(), "settings_memory_new_caption", 18.0f);
            auto create = bar_row(707, "settings_memory_create");
            auto fieldChrome = hanabi::surface::field(w - 120.0f, 11);
            fieldChrome.with_border(theme::border_raised(), pixels(1.0f));
            auto name = hanabi::ui::edged_text_input(
                ctx, mk(create.ent(), 1), app.memoryNewKeyDraft, fieldChrome,
                "settings_memory_new_name",
                hanabi::surface::kFieldH * hanabi::surface::kFieldFontRatio);
            hanabi::a11y::set_name(name.ent(), "New memory file name");
            if (small_button(create.ent(), 2, "New file", 100, "settings_memory_create_button",
                             !app.memoryNewKeyDraft.empty() && !m.busy())) {
                m.requestCreateKey = app.memoryNewKeyDraft;
                app.memoryNewKeyDraft.clear();
            }
        }
        const bool err = !m.error.empty();
        line(708,
             err ? m.error
                 : (!m.notice.empty() ? m.notice
                                      : (m.busy() ? std::string("Working\xe2\x80\xa6")
                                                  : std::string("Files the agent reads as "
                                                                "memory, kept with your account."))),
             err ? theme::destructive() : theme::text_faint(), "settings_memory_note");
        if (err && !m.listed && !m.busy() &&
            small_button(parent, 709, "Try again", 100, "settings_memory_retry")) {
            m.error.clear();
            m.requestList = true;
            m.requestListPath = m.path;
        }
    }

    void render_templates_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app) {
        row_name(ctx, parent, 610, "Saved templates", "settings_templates_label");
        const auto& templates = Settings::get().get_templates();
        std::string removeName;
        for (std::size_t i = 0; i < templates.size(); ++i) {
            const auto& t = templates[i];
            auto row = div(ctx, mk(parent, 620 + static_cast<int>(i)),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(content_w()),
                                             pixels(hanabi::control::kComfortableHitTarget)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("settings_template_row_" + t.name));
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label("/" + t.name + "  \xc2\xb7  " +
                                hanabi::templates::first_line(t.text))
                    .with_size(ComponentSize{pixels(content_w() - 90.0f), pixels(22)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("settings_template_" + t.name));
            auto remove = button(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_label("Remove")
                    .with_size(ComponentSize{pixels(80), pixels(26)})
                    .with_transparent_bg()
                    .with_border(theme::border_raised(), pixels(1.0f))
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_corner_radius(6.0f)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_debug_name("settings_template_remove_" + t.name));
            if (remove) removeName = t.name;
        }
        if (!removeName.empty()) Settings::get().remove_template(removeName);

        const float fieldW = content_w();
        // The fields sit on the card (panel_bg_2), where the standard field
        // chrome's window hairline has no edge: the raised one, and a
        // caption above each, since an empty field says nothing itself.
        const auto caption = [&](int id, const char* words, const char* dbg) {
            div(ctx, mk(parent, id),
                ComponentConfig{}
                    .with_label(words)
                    .with_size(ComponentSize{pixels(fieldW), pixels(18)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name(dbg));
        };
        auto fieldChrome = [&] {
            auto c = hanabi::surface::field(fieldW, 11);
            c.with_border(theme::border_raised(), pixels(1.0f));
            return c;
        };
        caption(694, "Name (what you type after the slash)", "settings_template_name_caption");
        auto name = hanabi::ui::edged_text_input(
            ctx, mk(parent, 690), app.templateNameDraft, fieldChrome(),
            "settings_template_name",
            hanabi::surface::kFieldH * hanabi::surface::kFieldFontRatio);
        hanabi::a11y::set_name(name.ent(), "Template name");
        caption(695, "Text", "settings_template_text_caption");
        auto text = hanabi::ui::edged_text_input(
            ctx, mk(parent, 691), app.templateTextDraft, fieldChrome(),
            "settings_template_text",
            hanabi::surface::kFieldH * hanabi::surface::kFieldFontRatio);
        hanabi::a11y::set_name(text.ent(), "Template text");
        auto save = button(ctx, mk(parent, 692),
            ComponentConfig{}
                .with_label("Save template")
                .with_size(ComponentSize{pixels(140), pixels(28)})
                .with_custom_background(theme::accent())
                .with_custom_text_color(theme::Color{255, 255, 255, 255})
                .with_font_size(theme::type::SM)
                .with_corner_radius(6.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_debug_name("settings_template_save"));
        if (save) {
            std::vector<std::string_view> builtins;
            for (const auto& c : hanabi::slash::all()) builtins.push_back(c.name);
            app.templateNotice = Settings::get().add_template(
                app.templateNameDraft, app.templateTextDraft, builtins);
            if (app.templateNotice.empty()) {
                app.templateNameDraft.clear();
                app.templateTextDraft.clear();
            }
        }
        div(ctx, mk(parent, 693),
            ComponentConfig{}
                .with_label(app.templateNotice.empty()
                                ? std::string("Type /name in the composer to put "
                                              "a template's text in the box.")
                                : app.templateNotice)
                .with_size(ComponentSize{pixels(content_w()), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(app.templateNotice.empty()
                                            ? theme::text_faint()
                                            : theme::destructive())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("settings_template_note"));
    }

    template <typename Fn>
    void radio_list(UIContext<InputAction>& ctx, Entity& parent, int baseId,
                    const std::vector<std::string>& labels, int selectedIdx,
                    const std::string& dbg, Fn onPick) {
        const int n = static_cast<int>(labels.size());
        auto col = div(ctx, mk(parent, baseId),
            ComponentConfig{}
                .with_size(ComponentSize{
                    pixels(content_w()),
                    pixels((kSegBtnH + kRadioGap) * static_cast<float>(n))})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_list"));
        anchor_control(col.ent());
        for (int i = 0; i < n; ++i) {
            const bool sel = (i == selectedIdx);
            auto btn = button(ctx, mk(col.ent(), i + 1),
                ComponentConfig{}
                    .with_label(labels[static_cast<size_t>(i)])
                    .with_size(ComponentSize{pixels(content_w()),
                                             pixels(kSegBtnH)})
                    .with_margin(Margin{.bottom = pixels(kRadioGap)})
                    .with_padding(Padding{.left = pixels(10)})
                    .with_custom_background(sel ? theme::button_primary()
                                                : theme::button_secondary())
                    .with_custom_hover_bg(sel ? theme::button_primary()
                                              : theme::button_hover_on(theme::panel_bg_2()))
                    .with_custom_text_color(sel ? theme::on_accent()
                                                : theme::text_primary())
                    .with_font_size(theme::type::MD)
                    .with_alignment(TextAlignment::Left)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.35f)
                    .with_debug_name(dbg + "_" + std::to_string(i)));
            if (btn) onPick(i);
        }
        const int stepped = activated_index(selectedIdx, n);
        if (stepped >= 0) onPick(stepped);
    }

    static constexpr float kRadioGap = 4.0f;

    // Timestamps on transcript rows: Off / On. Local to this machine, so it
    // persists without going near the sync-dirty flag.
    // The order inside every sidebar section. Oldest first needs creation
    // times the catalog does not carry; choosing it starts the walk that
    // learns them (loader_system), and rows not reached yet sit last.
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
    // (Metamate Space, else workspace folder), Folder, Status (Pinned and
    // Recents only) or None (one list).
    void render_group_by_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 606, "Group threads by", "settings_group_by_label");
        const std::string g = Settings::get().get_session_grouping();
        const int idx = g == "folder" ? 1 : g == "status" ? 2 : g == "origin" ? 3
                      : g == "node" ? 4 : g == "flat" ? 5 : 0;
        // Origin (the reference's Group by Origin): one section per place a
        // thread was started -- chat, cli, metamate, web...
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
        row_name(ctx, parent, 140, "Keyboard shortcuts",
                 "settings_shortcuts_label");
        auto open = button(
            ctx, mk(parent, 141),
            ComponentConfig{}
                .with_label("Customize shortcuts...")
                .with_size(ComponentSize{pixels(content_w()), pixels(kSegBtnH)})
                .with_custom_background(theme::panel_bg_2())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_border(theme::border(), pixels(1.0f))
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_debug_name("settings_open_shortcuts"));
        if (open) {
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
        real_segmented(ctx, parent, 143, {"Hide", "Show"}, on ? 1 : 0,
                       "settings_subagents",
                       [](int i) {
                           Settings::get().set_show_finished_subagents(i == 1);
                       });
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
        real_segmented(ctx, parent, 147, {"Hidden", "Shown"}, on ? 1 : 0,
                       "settings_reasoning",
                       [](int i) {
                           Settings::get().set_show_reasoning(i == 1);
                       });
    }

    // Long messages: fold a very long one behind a "Show more" button, or
    // render every one at full length.
    void render_foldlong_row(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 148, "Long messages", "settings_foldlong_label");
        const bool on = Settings::get().get_fold_long_messages();
        real_segmented(ctx, parent, 149, {"Full", "Fold"}, on ? 1 : 0,
                       "settings_foldlong",
                       [](int i) {
                           Settings::get().set_fold_long_messages(i == 1);
                       });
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
        real_segmented(ctx, parent, 131, {"Off", "Ping"}, on ? 1 : 0,
                       "settings_notif",
                       [master](int i) {
                           if (!master) return;
                           Settings::get().set_notification_sound(i == 1);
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
    // Normal / MM3; puffin_gaps.md D51).
    void render_icon_set_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 740, "Icons", "settings_icon_set_label");
        const bool mm3 = Settings::get().get_icon_set() == "mm3";
        real_segmented(ctx, parent, 741, {"Normal", "MM3"}, mm3 ? 1 : 0, "settings_icon_set",
                       [](int i) { Settings::get().set_icon_set(i == 1 ? "mm3" : "normal"); });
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
        pendingRowLine_ = nullptr;
        auto row = div(ctx, mk(parent, baseId),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_row"));
        anchor_control(row.ent());
        constexpr float kBtnW = hanabi::control::kComfortableHitTarget;
        constexpr float kH = hanabi::control::kComfortableHitTarget;
        constexpr float kGroupPad = 2.0f;
        const float readW = std::ceil(theme::text_px(readout.c_str(), theme::type::SM)) + 16.0f;
        auto group = div(ctx, mk(row.ent(), 90),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kBtnW * 2.0f + readW + kGroupPad * 2.0f), pixels(kH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(kGroupPad), .left = pixels(kGroupPad)})
                .with_custom_background(theme::panel_bg_2())
                .with_corner_radius(7.0f)
                .with_debug_name(dbg + "_group"));
        const auto step_button = [&](int id, const char* glyph, bool enabled, const std::string& name) {
            auto btn = button(ctx, mk(group.ent(), id),
                ComponentConfig{}
                    .with_label(glyph)
                    .with_size(ComponentSize{pixels(kBtnW), pixels(kH)})
                    .with_custom_background(theme::panel_bg_2())
                    .with_custom_hover_bg(enabled ? theme::button_hover_on(theme::panel_bg_2()) : theme::panel_bg_2())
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
        row_name(ctx, parent, 30, "Signed in as", "settings_identity");
        std::string line;
        theme::Color col = theme::text_secondary();
        if (app.settingsState == ecs::LoadState::Loading) {
            line = "checking\xe2\x80\xa6";
        } else if (app.settingsState == ecs::LoadState::Error) {
            line = "couldn't reach the backend";
            col = theme::tag_blocked_fg();
        } else if (app.settings.ok) {
            // e.g. "gabeochoa@\u2026  \u00b7  19048 sessions  \u00b7  62 schedules"
            line = app.settings.user_id.empty() ? "(no identity)"
                                                : app.settings.user_id;
            if (app.settings.session_count >= 0)
                line += "  \xc2\xb7  " +
                        std::to_string(app.settings.session_count) + " sessions";
            if (app.settings.schedule_count >= 0)
                line += "  \xc2\xb7  " +
                        std::to_string(app.settings.schedule_count) +
                        " schedules";
            col = theme::text_secondary();
        } else {
            // Idle with no data — the backend doesn't expose settings, or mock.
            line = "not available on this backend";
        }
        auto readout = div(ctx, mk(parent, 31),
            ComponentConfig{}
                .with_label(line)
                .with_size(ComponentSize{percent(1.0f), pixels(20)})
                .with_margin(Margin{.top = pixels(4)})
                .with_transparent_bg()
                .with_custom_text_color(col)
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("settings_account_value"));
        anchor_control(readout.ent());

    }

    void theme_choice(UIContext<InputAction>& ctx, Entity& parent, int id,
                      const std::string& label, const std::string& value,
                      AppComponent& app, float segW = 102.0f,
                      bool trailingGap = true) {
        bool selected = (app.themeChoice == value);
        auto btn = button(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(segW), pixels(kSegBtnH)})
                .with_margin(Margin{.right = pixels(trailingGap ? 6.0f : 0.0f)})
                .with_custom_background(selected ? theme::button_primary()
                                                 : theme::button_secondary())
                .with_custom_hover_bg(selected ? theme::button_primary()
                                               : theme::button_hover_on(theme::panel_bg_2()))
                .with_custom_text_color(selected ? theme::on_accent()
                                                 : theme::text_primary())
                .with_font_size(theme::type::MD)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.35f)
                .with_debug_name("settings_theme_" + value));
        if (btn) apply_theme(app, value);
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
        s.set_theme(value);
        s.write_save_file();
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
        row_name_with(ctx, parent, 160, "Accent",
                      "   \xc2\xb7   " +
                          swatch_label(theme::accent_choice(),
                                       theme::kAccentSwatches,
                                       std::size(theme::kAccentSwatches)),
                      "settings_accent_label");
        auto row = swatch_row(ctx, parent, 161, "settings_accent_row");
        anchor_control(row.ent());
        const float segW = swatch_seg_w(std::size(theme::kAccentSwatches) + 1);
        swatch_btn(ctx, row.ent(), 1, "Default", theme::kDefaultChoice, segW,
                   true, "settings_accent_", theme::accent_choice(),
                   [](const std::string& k) { apply_accent(k); });
        int id = 2;
        for (const auto& sw : theme::kAccentSwatches) {
            const bool last = (&sw == std::end(theme::kAccentSwatches) - 1);
            swatch_btn(ctx, row.ent(), id++, sw.label, sw.key, segW, !last,
                       "settings_accent_", theme::accent_choice(),
                       [](const std::string& k) { apply_accent(k); });
        }
        if (const std::string next = stepped_swatch(
                theme::accent_choice(), theme::kAccentSwatches,
                std::size(theme::kAccentSwatches));
            !next.empty())
            apply_accent(next);
    }

    void render_highlight_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app) {
        (void)app;
        row_name_with(ctx, parent, 162, "Find highlight",
                      "   \xc2\xb7   " +
                          swatch_label(theme::highlight_choice(),
                                       theme::kHighlightSwatches,
                                       std::size(theme::kHighlightSwatches)),
                      "settings_highlight_label");
        auto row = swatch_row(ctx, parent, 163, "settings_highlight_row");
        anchor_control(row.ent());
        const float segW = swatch_seg_w(std::size(theme::kHighlightSwatches) + 1);
        swatch_btn(ctx, row.ent(), 1, "Default", theme::kDefaultChoice, segW,
                   true, "settings_highlight_", theme::highlight_choice(),
                   [](const std::string& k) { apply_highlight(k); });
        int id = 2;
        for (const auto& sw : theme::kHighlightSwatches) {
            const bool last = (&sw == std::end(theme::kHighlightSwatches) - 1);
            swatch_btn(ctx, row.ent(), id++, sw.label, sw.key, segW, !last,
                       "settings_highlight_", theme::highlight_choice(),
                       [](const std::string& k) { apply_highlight(k); });
        }
        if (const std::string next = stepped_swatch(
                theme::highlight_choice(), theme::kHighlightSwatches,
                std::size(theme::kHighlightSwatches));
            !next.empty())
            apply_highlight(next);
    }

    std::string stepped_swatch(const std::string& current,
                               const theme::Swatch* list, size_t n) const {
        const int count = static_cast<int>(n) + 1;
        int cur = 0;
        for (size_t i = 0; i < n; ++i)
            if (list[i].key == current) cur = static_cast<int>(i) + 1;
        const int stepped = activated_index(cur, count);
        if (stepped < 0) return {};
        return stepped == 0 ? std::string(theme::kDefaultChoice)
                            : list[static_cast<size_t>(stepped - 1)].key;
    }

    static std::string swatch_label(const std::string& key,
                                    const theme::Swatch* list, size_t n) {
        const theme::Swatch* sw = theme::find_swatch(list, n, key);
        return sw ? sw->label : "Default";
    }

    afterhours::ui::imm::ElementResult swatch_row(
        UIContext<InputAction>& ctx, Entity& parent, int id,
        const std::string& dbg) {
        return div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(dbg));
    }

    float swatch_seg_w(size_t segments) const {
        constexpr float kSegGap = 6.0f;
        const float n = static_cast<float>(segments);
        return (content_w() - kSegGap * (n - 1.0f)) / n;
    }

    // One swatch button. The chosen one is filled with the colour it selects
    // (not the generic accent fill the other segmented controls use) so the row
    // reads as a set of colours rather than a set of words.
    template <typename Apply>
    void swatch_btn(UIContext<InputAction>& ctx, Entity& parent, int id,
                    const std::string& label, const std::string& key,
                    float segW, bool trailingGap, const std::string& dbgPrefix,
                    const std::string& current, Apply apply) {
        const bool selected = (current == key);
        auto btn = button(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(segW), pixels(kSegBtnH)})
                .with_margin(Margin{.right = pixels(trailingGap ? 6.0f : 0.0f)})
                .with_custom_background(selected ? theme::button_primary()
                                                 : theme::button_secondary())
                .with_custom_hover_bg(selected ? theme::button_primary()
                                               : theme::button_hover_on(theme::panel_bg_2()))
                .with_custom_text_color(selected ? theme::on_accent()
                                                 : theme::text_primary())
                .with_font_size(theme::type::MD)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.35f)
                .with_debug_name(dbgPrefix + key));
        if (btn) apply(key);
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

    void render_footnote(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app) {
        std::string note =
            app.themeChoice == "system"
                ? "System follows the OS soon; using Dark for now."
                : "Persists across relaunch. Esc or click outside to close.";
        // Append the app version (single source of truth: src/version.h) so the
        // in-app About line and `--version` never drift.
        note += "   \xc2\xb7   hanabi ";
        note += hanabi::kVersion;
        div(ctx, mk(parent, 4),
            ComponentConfig{}
                .with_label(note)
                .with_size(ComponentSize{percent(1.0f), pixels(kFootnoteH)})
                .with_margin(Margin{.top = pixels(kFootnoteGap)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(FontSize::Small)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("settings_footnote"));
    }

    static float pw_title() { return 300.0f; }

    void render_new_line_row(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 152, "New line with", "settings_new_line");
        const bool cmdReturn =
            Settings::get().get_send_key() == hanabi::kSendKeyCmdReturn;
        const std::string answer =
            cmdReturn ? "Return  \xc2\xb7  Cmd+Return sends"
                      : "Shift+Return  \xc2\xb7  Cmd+Return also sends";
        auto readout = div(ctx, mk(parent, 153),
            ComponentConfig{}
                .with_label(answer)
                .with_size(ComponentSize{
                    pixels(content_w()),
                    pixels(hanabi::control::kComfortableHitTarget)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("settings_new_line_value"));
        anchor_control(readout.ent());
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
        row_name(ctx, parent, 198, "Ask before quitting with Cmd+Q",
                 "settings_confirm_quit");
        const bool on = Settings::get().get_confirm_quit();
        real_switch(ctx, parent, 199, on, "settings_confirm_quit",
                    [](bool v) { Settings::get().set_confirm_quit(v); });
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
        help_line(ctx, parent, 777,
                  "Each command has its own switch and recorder below. There "
                  "is no master switch, because a plain letter doing something "
                  "nobody asked for is why they ship off one at a time.",
                  "settings_inbox_triage_help");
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
        real_segmented(ctx, parent, 157, {"Stay put", "Jump"}, on ? 1 : 0,
                       "settings_jump_latest",
                       [](int i) { Settings::get().set_jump_to_latest(i == 1); });
    }

    void render_minimap_row(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app) {
        (void)app;
        row_name(ctx, parent, 158, "Chat minimap", "settings_minimap");
        const bool on = Settings::get().get_show_minimap();
        real_segmented(ctx, parent, 159, {"Hidden", "Shown"}, on ? 1 : 0,
                       "settings_minimap",
                       [](int i) { Settings::get().set_show_minimap(i == 1); });
    }

    // Why macOS is blocking notifications, at the top of the pane that
    // promises them. Never-asked, refused and a checkout build that cannot
    // hold a grant are three different problems with three different fixes,
    // and only one of them is in System Settings.
    void render_notification_blocking(UIContext<InputAction>& ctx, Entity& parent,
                                      float inner) {
        const int state = native_permission_notifications();
        if (state == 1) return;
        const char* words =
            state == 2   ? "macOS isn't allowing notifications from this app, so "
                           "nothing below can post a banner. The chime still works."
            : state == 3 ? "macOS hasn't been asked about notifications yet. The "
                           "first banner this app tries to post is what asks."
            : state == 4 ? "This copy runs from a checkout and can't hold a "
                           "notification grant, so banners stay silent however "
                           "the switches below stand. The chime is the cue it has."
                         : "This Mac couldn't say whether notifications are allowed.";
        auto card = div(ctx, mk(parent, 4),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(inner), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(10), .right = pixels(16),
                                      .bottom = pixels(10), .left = pixels(16)})
                .with_margin(Margin{.top = pixels(10)})
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::border(), pixels(1.0f))
                .with_corner_radius(12.0f)
                .with_debug_name("settings_notification_blocking"));
        const float held = active_col_w_;
        active_col_w_ = inner - 32.0f;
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
                                 AppComponent& app) {
        (void)app;
        const bool quiet = Settings::get().notifications_are_quiet();
        auto row = div(ctx, mk(parent, 120),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(30)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_quiet_preset_row"));
        int at = 1;
        const auto press = [&](const char* label, const char* dbg, bool enabled) {
            const float w =
                std::ceil(theme::text_px(label, theme::type::SM)) + 24.0f;
            auto btn = button(ctx, mk(row.ent(), at++),
                ComponentConfig{}
                    .with_label(label)
                    .with_size(ComponentSize{pixels(w), pixels(24)})
                    .with_margin(Margin{.right = pixels(8)})
                    .with_custom_background(theme::button_secondary())
                    .with_custom_hover_bg(theme::hover_over(theme::button_secondary()))
                    .with_border(theme::border(), pixels(1.0f))
                    .with_custom_text_color(enabled ? theme::text_primary()
                                                    : theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_disabled(!enabled)
                    .with_corner_radius(6.0f)
                    .with_debug_name(dbg));
            anchor_control(btn.ent());
            return enabled && static_cast<bool>(btn);
        };
        if (press("Quiet: session banners off", "settings_quiet_apply", !quiet))
            Settings::get().apply_quiet_notifications();
        if (Settings::get().can_undo_quiet() &&
            press("Undo Quiet", "settings_quiet_undo", true))
            Settings::get().undo_quiet_notifications();
        if (press("Default notifications", "settings_quiet_defaults", true))
            Settings::get().apply_default_notifications();
        help_line(ctx, parent, 121,
                  quiet ? "Applied. Session banners, the chime and spoken alerts "
                          "are off; the Dock badge still counts. Moving any of "
                          "those switches by hand ends Quiet, and Undo goes with it."
                        : "One press turns the session kinds, the chime and spoken "
                          "alerts off, and remembers the exact set it replaced. "
                          "There is no chat here yet, so Quiet keeps nothing back.",
                  "settings_quiet_help");
    }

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

    void render_notify_kind_row(UIContext<InputAction>& ctx, Entity& parent, int slot,
                                const char* title, const char* dbg, bool on,
                                void (*set)(bool)) {
        row_name(ctx, parent, 260 + slot * 2, title, dbg);
        real_switch(ctx, parent, 261 + slot * 2, on, dbg, set);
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
                            AppComponent& app) {
        const std::string current = current_palette(app);
        row_name_with(ctx, parent, 190, "Palette", "   \xc2\xb7   " + current,
                      "settings_palette");
        // System, then every filed preset in its own canvas and ink. A
        // names-only list would make thirty-three themes thirty-three
        // guesses, so each chip wears the ground it would paint.
        struct Entry { std::string key, label; theme::Color ground, ink; };
        std::vector<Entry> entries{{"system", "System", theme::panel_bg_2(),
                                    theme::text_primary()}};
        for (const auto& p : hanabi::theme_presets::kPresets) {
            const auto paint = [](std::uint32_t v) {
                return theme::Color{static_cast<unsigned char>(v >> 16),
                                    static_cast<unsigned char>(v >> 8),
                                    static_cast<unsigned char>(v), 255};
            };
            entries.push_back({p.key, p.label, paint(p.roles[0]), paint(p.roles[3])});
        }
        constexpr float kGap = 6.0f;
        constexpr int kPerRow = 4;
        const float segW = (content_w() - kGap * (kPerRow - 1)) / kPerRow;
        const int n = static_cast<int>(entries.size());
        int cur = 0;
        for (int i = 0; i < n; ++i)
            if (app.themeChoice == entries[static_cast<size_t>(i)].key) cur = i;
        for (int rowIdx = 0; rowIdx * kPerRow < n; ++rowIdx) {
            auto row = div(ctx, mk(parent, 191 + rowIdx),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                    .with_margin(Margin{.top = pixels(rowIdx == 0 ? 0.0f : kGap)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name(rowIdx == 0 ? std::string("settings_palette_row") : "settings_palette_row_" + std::to_string(rowIdx)));
            anchor_control(row.ent());
            for (int j = 0; j < kPerRow; ++j) {
                const int i = rowIdx * kPerRow + j;
                if (i >= n) break;
                const Entry& e = entries[static_cast<size_t>(i)];
                const bool sel = i == cur;
                auto btn = button(ctx, mk(row.ent(), j + 1),
                    ComponentConfig{}
                        .with_label(e.label)
                        .with_size(ComponentSize{pixels(segW), pixels(kSegBtnH)})
                        .with_margin(Margin{.right = pixels(j == kPerRow - 1 ? 0.0f : kGap)})
                        .with_custom_background(e.ground)
                        .with_custom_hover_bg(theme::hover_over(e.ground))
                        .with_custom_text_color(e.ink)
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Center)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_justify_content(JustifyContent::Center)
                        .with_align_items(AlignItems::Center)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_border(sel ? theme::button_primary() : theme::border(),
                                     pixels(sel ? 2.0f : 1.0f))
                        .with_roundness(0.35f)
                        .with_debug_name("settings_palette_" + e.key));
                if (btn) apply_theme(app, e.key);
            }
        }
        if (const int stepped = activated_index(cur, n); stepped >= 0)
            apply_theme(app, entries[static_cast<size_t>(stepped)].key);
    }

    void render_background_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app) {
        (void)app;
        namespace bg = hanabi::background;
        const bg::Preset current = bg::preset_from_key(Settings::get().get_background());
        row_name_with(ctx, parent, 300, "Background",
                      std::string("   \xc2\xb7   ") + bg::label_of(current), "settings_background");
        constexpr float kGap = 6.0f;
        constexpr int kPerRow = 4;
        const float segW = (content_w() - kGap * (kPerRow - 1)) / static_cast<float>(kPerRow);
        const int n = static_cast<int>(bg::kPresetCount);
        int cur = 0;
        for (int i = 0; i < n; ++i)
            if (bg::kPresets[static_cast<size_t>(i)].preset == current) cur = i;
        for (int rowIdx = 0; rowIdx * kPerRow < n; ++rowIdx) {
            auto row = div(ctx, mk(parent, 301 + rowIdx),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                    .with_margin(Margin{.top = pixels(rowIdx == 0 ? 0.0f : kGap)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("settings_background_row_" + std::to_string(rowIdx)));
            anchor_control(row.ent());
            for (int j = 0; j < kPerRow; ++j) {
                const int i = rowIdx * kPerRow + j;
                if (i >= n) break;
                const auto& entry = bg::kPresets[static_cast<size_t>(i)];
                const bool sel = i == cur;
                auto btn = button(ctx, mk(row.ent(), j + 1),
                    ComponentConfig{}
                        .with_label(entry.label)
                        .with_size(ComponentSize{pixels(segW), pixels(kSegBtnH)})
                        .with_margin(Margin{.right = pixels(j == kPerRow - 1 ? 0.0f : kGap)})
                        .with_custom_background(sel ? theme::button_primary() : theme::panel_bg_2())
                        .with_custom_hover_bg(sel ? theme::button_primary() : theme::button_hover_on(theme::panel_bg_2()))
                        .with_custom_text_color(sel ? theme::on_accent() : theme::text_primary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Center)
                        .with_justify_content(JustifyContent::Center)
                        .with_align_items(AlignItems::Center)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_roundness(0.35f)
                        .with_debug_name(std::string("settings_background_") + entry.key));
                if (btn) Settings::get().set_background(entry.key);
            }
            if (const int stepped = activated_index(cur, n); stepped >= 0)
                Settings::get().set_background(bg::kPresets[static_cast<size_t>(stepped)].key);
        }
        // The store's own controls (kt-nede): the solid preset's colour, the
        // photo preset's file. Shown only for the preset they belong to.
        if (current == bg::Preset::Solid) {
            const std::string curColour = Settings::get().get_background_color();
            auto row = div(ctx, mk(parent, 310),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                    .with_margin(Margin{.top = pixels(kGap)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("settings_background_colour_row"));
            anchor_control(row.ent());
            const float swW = (content_w() - kGap * 5.0f) / 6.0f;
            for (std::size_t i = 0; i < bg::kColourCount; ++i) {
                const bg::ColourEntry& e = bg::kColours[i];
                const bg::Rgba c = bg::rgba_from_hex(e.hex, {0, 0, 0, 1});
                const auto byte = [](float v) {
                    return static_cast<unsigned char>(
                        std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
                };
                const theme::Color fill{byte(c.r), byte(c.g), byte(c.b), 255};
                const bool light = (0.299f * c.r + 0.587f * c.g + 0.114f * c.b) > 0.6f;
                const bool sel = curColour == e.key;
                auto btn = button(ctx, mk(row.ent(), static_cast<int>(i) + 1),
                    ComponentConfig{}
                        .with_label(e.label)
                        .with_size(ComponentSize{pixels(swW), pixels(kSegBtnH)})
                        .with_margin(Margin{.right = pixels(i + 1 == bg::kColourCount ? 0.0f : kGap)})
                        .with_custom_background(fill)
                        .with_custom_hover_bg(fill)
                        .with_custom_text_color(light ? theme::Color{30, 30, 34, 255}
                                                      : theme::Color{245, 245, 248, 255})
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Center)
                        .with_justify_content(JustifyContent::Center)
                        .with_align_items(AlignItems::Center)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_border(sel ? theme::button_primary() : theme::border(), pixels(sel ? 2.0f : 1.0f))
                        .with_roundness(0.35f)
                        .with_debug_name(std::string("settings_background_colour_") + e.key));
                if (btn) Settings::get().set_background_color(e.key);
            }
        }
        if (current == bg::Preset::Photo) {
            const std::string photo = Settings::get().get_background_photo();
            auto row = div(ctx, mk(parent, 311),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                    .with_margin(Margin{.top = pixels(kGap)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("settings_background_photo_row"));
            anchor_control(row.ent());
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(photo.empty() ? std::string("No photo chosen")
                                              : photo.substr(photo.find_last_of('/') + 1))
                    .with_size(ComponentSize{pixels(content_w() - 212.0f), pixels(kSegBtnH)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("settings_background_photo_name"));
            auto choose = button(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_label("Choose\xe2\x80\xa6")
                    .with_size(ComponentSize{pixels(100), pixels(kSegBtnH)})
                    .with_margin(Margin{.right = pixels(kGap)})
                    .with_custom_background(theme::panel_bg_2())
                    .with_custom_hover_bg(theme::button_hover_on(theme::panel_bg_2()))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.35f)
                    .with_debug_name("settings_background_photo_choose"));
            if (choose) {
                std::string picked;
                if (ask_for_photo(&picked)) Settings::get().set_background_photo(picked);
            }
            if (!photo.empty()) {
                auto clear = button(ctx, mk(row.ent(), 3),
                    ComponentConfig{}
                        .with_label("Clear")
                        .with_size(ComponentSize{pixels(100), pixels(kSegBtnH)})
                        .with_custom_background(theme::panel_bg_2())
                        .with_custom_hover_bg(theme::button_hover_on(theme::panel_bg_2()))
                        .with_custom_text_color(theme::text_primary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Center)
                        .with_justify_content(JustifyContent::Center)
                        .with_align_items(AlignItems::Center)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_roundness(0.35f)
                        .with_debug_name("settings_background_photo_clear"));
                if (clear) Settings::get().set_background_photo("");
            }
        }
        div(ctx, mk(parent, 305),
            ComponentConfig{}
                .with_label("My shaders (your own fragment programs) wait on the renderer's "
                            "user-shader path.")
                .with_size(ComponentSize{pixels(content_w()), pixels(kRowNameH)})
                .with_margin(Margin{.top = pixels(4.0f)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::MICRO)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("settings_background_note"));
    }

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

    void render_side_size_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app, bool user) {
        (void)app;
        row_name(ctx, parent, user ? 772 : 774, user ? "Your messages size" : "Replies size",
                 user ? "settings_user_text_size" : "settings_assistant_text_size");
        const double scale = Settings::get().get_side_text_scale(user);
        const int sel = scale < 0.95 ? 0 : scale > 1.05 ? 2 : 1;
        real_segmented(ctx, parent, user ? 773 : 775, {"Smaller", "Same", "Larger"}, sel,
                       user ? "settings_user_text_size" : "settings_assistant_text_size",
                       [user](int i) {
                           static constexpr double kScales[] = {0.9, 1.0, 1.15};
                           Settings::get().set_side_text_scale(user, kScales[i]);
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
                             });
    }

    // One side's message typeface. "App font" is the absence of a choice, not
    // a family of its own, so a reader who never touches this keeps whatever
    // the app font becomes.
    template <typename Apply>
    void render_side_font_row(UIContext<InputAction>& ctx, Entity& parent,
                              int id, const std::string& title,
                              const std::string& dbg,
                              const std::string& current, Apply apply) {
        row_name(ctx, parent, id, title, dbg);
        const auto& families = hanabi::fonts::families();
        std::vector<std::string> labels{"App font"};
        std::vector<std::string> keys{std::string{}};
        for (const auto& choice : families) {
            labels.push_back(choice.label);
            keys.push_back(choice.key);
        }
        int sel = 0;
        for (size_t i = 0; i < keys.size(); ++i)
            if (keys[i] == current) sel = static_cast<int>(i);
        real_segmented(ctx, parent, id + 1, labels, sel, dbg,
                       [keys, apply](int i) {
                           apply(keys[static_cast<size_t>(i)]);
                       });
    }

    // Which mark kinds the rail draws. Each is its own switch because hiding
    // "everything except asks" is the request; a single on/off is the setting
    // one row above this one.
    void render_minimap_marks_row(UIContext<InputAction>& ctx, Entity& parent,
                                  AppComponent& app) {
        (void)app;
        const std::string hidden = Settings::get().get_minimap_hidden_marks();
        const bool railOn = Settings::get().get_show_minimap();
        int shown = 0;
        for (const auto mark : hanabi::minimap::kAllMarks)
            if (!hanabi::minimap::mark_hidden(hidden, mark)) ++shown;
        row_name_with(ctx, parent, 196, "Marks on the minimap",
                      railOn ? "   \xc2\xb7   " + std::to_string(shown) +
                                   " of " +
                                   std::to_string(
                                       hanabi::minimap::kAllMarks.size())
                             : std::string("   \xc2\xb7   the minimap is off"),
                      "settings_minimap_marks");
        auto row = div(ctx, mk(parent, 197),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()),
                                         pixels(kThemeRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_minimap_marks_row"));
        anchor_control(row.ent());

        constexpr float kGap = 6.0f;
        const int n = static_cast<int>(hanabi::minimap::kAllMarks.size());
        const float segW = (content_w() - kGap * (n - 1)) / static_cast<float>(n);
        static const char* kLabels[6] = {"Starred", "Tools", "Replies", "Asks",
                                         "Events", "Quiet"};
        for (int i = 0; i < n; ++i) {
            const auto mark = hanabi::minimap::kAllMarks[static_cast<size_t>(i)];
            const bool on = !hanabi::minimap::mark_hidden(hidden, mark);
            auto btn = button(ctx, mk(row.ent(), i + 1),
                ComponentConfig{}
                    .with_label(kLabels[i])
                    .with_size(ComponentSize{pixels(segW), pixels(kSegBtnH)})
                    .with_margin(Margin{.right =
                                            pixels(i == n - 1 ? 0.0f : kGap)})
                    .with_custom_background(on && railOn
                                                ? theme::button_primary()
                                                : theme::button_secondary())
                    .with_custom_hover_bg(on && railOn
                                              ? theme::button_primary()
                                              : theme::button_hover_on(theme::panel_bg_2()))
                    .with_custom_text_color(on && railOn ? theme::on_accent()
                                            : railOn ? theme::text_primary()
                                                     : theme::text_faint())
                    .with_font_size(theme::type::MD)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.35f)
                    .with_debug_name(std::string("settings_mark_") +
                                     std::string(hanabi::minimap::mark_key(
                                         mark))));
            hanabi::a11y::set_name(btn.ent(),
                                   std::string(kLabels[i]) + " marks " +
                                       (on ? "shown" : "hidden"));
            if (btn && railOn)
                Settings::get().set_minimap_hidden_marks(
                    hanabi::minimap::toggle_mark(hidden, mark));
        }
        if (rowActivate_)
            Settings::get().set_minimap_hidden_marks(
                hanabi::minimap::toggle_mark(hidden,
                                             hanabi::minimap::kAllMarks[1]));
    }

    // ── Rows the registry gained with its panes ──────────────────────────
    //
    // Each of these reads or moves something real. Where the reference has
    // a control Hanabi cannot honour, the pane carries a gap note instead,
    // because a switch that persists a value nothing obeys is worse than
    // its absence.

    void readout_line(UIContext<InputAction>& ctx, Entity& parent, int id,
                      const std::string& text, const std::string& dbg,
                      bool anchor = true) {
        pendingRowLine_ = nullptr;
        auto line = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label(text)
                .with_size(ComponentSize{pixels(content_w()), pixels(20)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::MD)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(dbg));
        if (anchor) anchor_control(line.ent());
    }

    bool action_button(UIContext<InputAction>& ctx, Entity& parent, int id,
                       const std::string& label, const std::string& dbg,
                       bool enabled = true) {
        const float w =
            std::ceil(theme::text_px(label.c_str(), theme::type::SM)) + 24.0f;
        auto row = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(30)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_row"));
        auto btn = button(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(w), pixels(24)})
                .with_custom_background(theme::button_secondary())
                .with_custom_hover_bg(theme::hover_over(theme::button_secondary()))
                .with_border(theme::border(), pixels(1.0f))
                .with_custom_text_color(enabled ? theme::text_primary()
                                                : theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_disabled(!enabled)
                .with_corner_radius(6.0f)
                .with_debug_name(dbg));
        anchor_control(btn.ent());
        return enabled && (static_cast<bool>(btn) || rowActivate_);
    }

    void render_restore_views_row(UIContext<InputAction>& ctx, Entity& parent,
                                  AppComponent& app) {
        row_name(ctx, parent, 800, "Your views", "settings_views_label");
        const auto& store = Settings::get().saved_views();
        int saved = 0;
        std::string names;
        for (const auto& view : store.all()) {
            if (view.builtIn) continue;
            ++saved;
            if (!names.empty()) names += ", ";
            names += view.name;
        }
        readout_line(ctx, parent, 801,
                     saved == 0 ? "No saved views yet. Save one from the list itself."
                                : std::to_string(saved) +
                                      (saved == 1 ? " saved view: " : " saved views: ") +
                                      names,
                     "settings_views_value", false);
        // Delete lives here, where the reference puts edit and delete for
        // ordinary views (only a pack shelf loses them). Custom views
        // stopped drawing as panel rows, which took the old row menu with
        // them and left a view nobody could remove. These buttons don't go
        // through action_button: its rowActivate_ arm would let Return on
        // the catalog row delete every view at once.
        {
            std::vector<std::pair<std::string, std::string>> mine;
            for (const auto& view : store.all())
                if (!view.builtIn) mine.emplace_back(view.id, view.name);
            int at = 0;
            for (const auto& [id, name] : mine) {
                auto row = div(ctx, mk(parent, 20000 + at++),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(content_w()), pixels(30)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_align_items(AlignItems::Center)
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_debug_name("settings_view_row_" + id));
                div(ctx, mk(row.ent(), 1),
                    ComponentConfig{}
                        .with_label(name)
                        .with_size(ComponentSize{
                            pixels(std::max(40.0f, content_w() - 84.0f)), pixels(20)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_primary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_roundness(0.0f)
                        .with_debug_name("settings_view_name_" + id));
                auto del = button(ctx, mk(row.ent(), 2),
                    ComponentConfig{}
                        .with_label("Delete")
                        .with_size(ComponentSize{pixels(76), pixels(24)})
                        .with_custom_background(theme::button_secondary())
                        .with_custom_hover_bg(theme::hover_over(theme::button_secondary()))
                        .with_border(theme::border(), pixels(1.0f))
                        .with_custom_text_color(theme::danger())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Center)
                        .with_justify_content(JustifyContent::Center)
                        .with_align_items(AlignItems::Center)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_corner_radius(6.0f)
                        .with_debug_name("settings_view_delete_" + id));
                if (del) {
                    const bool wasLit = app.savedViewId == id;
                    if (Settings::get().saved_views_mut().remove(id)) {
                        Settings::get().save_views();
                        if (wasLit) {
                            app.savedViewId.clear();
                            Settings::get().set_selected_view("");
                            app.sidebarPanel = "home";
                            Settings::get().set_sidebar_panel("home");
                        }
                    }
                    return;
                }
            }
        }
        const bool missing = store.has_deleted_built_ins();
        help_line(ctx, parent, 802,
                  missing ? "An original view is missing. Restoring brings the "
                            "missing ones back at their own rank and leaves yours alone."
                          : "Every original view is in the list. Delete one there and "
                            "this is where it comes back from.",
                  "settings_views_help");
        if (action_button(ctx, parent, 803, "Restore original views",
                          "settings_restore_views", missing)) {
            if (Settings::get().saved_views_mut().restore_defaults() > 0)
                Settings::get().save_views();
        }
    }

    void render_memory_usage_row(UIContext<InputAction>& ctx, Entity& parent,
                                 AppComponent& app) {
        row_name(ctx, parent, 810, "Kept in memory", "settings_memory_usage_label");
        readout_line(ctx, parent, 811,
                     std::to_string(app.transcriptCache.size()) + " of " +
                         std::to_string(model::kCacheMaxThreads) +
                         " transcripts  \xc2\xb7  " +
                         std::to_string(app.sessions.size()) +
                         " conversations in the catalog",
                     "settings_memory_usage_value", false);
        help_line(ctx, parent, 812,
                  "The last few threads you opened stay in memory so switching "
                  "back is instant. Clearing them costs nothing but a fetch.",
                  "settings_memory_usage_help");
        if (action_button(ctx, parent, 813, "Clear chat cache",
                          "settings_clear_chat_cache",
                          !app.transcriptCache.empty()))
            app.clear_transcript_cache();
    }

    void render_permission_row(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app, bool notifications) {
        (void)app;
        const int base = notifications ? 820 : 830;
        row_name(ctx, parent, base,
                 notifications ? "Notifications" : "Screen Recording",
                 notifications ? "settings_perm_notifications_label"
                               : "settings_perm_screen_label");
        const int state = notifications ? native_permission_notifications()
                                        : native_permission_screen_recording();
        const char* words = state == 1   ? "Allowed"
                            : state == 2 ? "Not allowed"
                            : state == 3 ? "Not asked yet"
                            : state == 4 ? "This copy cannot hold a grant"
                                         : "Unknown";
        readout_line(ctx, parent, base + 1, words,
                     notifications ? "settings_perm_notifications_value"
                                   : "settings_perm_screen_value",
                     false);
        help_line(ctx, parent, base + 2,
                  notifications
                      ? "Banners for runs that block, wait or finish. Opening this "
                        "pane never asks macOS for anything; the button does."
                      : "The screenshot chord photographs the window in front of "
                        "you. Without this grant macOS hands back an empty frame.",
                  notifications ? "settings_perm_notifications_help"
                                : "settings_perm_screen_help");
        if (state != 1 && state != 4 &&
            action_button(ctx, parent, base + 3, "Open System Settings",
                          notifications ? "settings_perm_notifications_open"
                                        : "settings_perm_screen_open")) {
            if (notifications) native_open_notifications_settings();
            else native_open_screen_recording_settings();
        }
    }

    void render_report_bug_row(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app) {
        row_name(ctx, parent, 840, "Report a bug", "settings_report_bug_label");
        help_line(ctx, parent, 841,
                  "Captures this window first, then opens the report with the "
                  "picture attached, so what gets filed is what you were "
                  "looking at.",
                  "settings_report_bug_help");
        if (action_button(ctx, parent, 842, "Report a bug\xe2\x80\xa6",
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
                  "The boundary you set in agentcloud, read from your account. A "
                  "new conversation asks for it, and /autocompact moves one "
                  "conversation without changing this.",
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
                            ? "agentcloud did not answer"
                            : "not read yet";
            } else {
                line += web.is_on(c->webSlug) ? "On for your account in agentcloud"
                                              : "Off for your account in agentcloud";
                if (const auto ok = web.supported(c->webSlug))
                    line += *ok ? "  \xc2\xb7  Supported in agentcloud for your account"
                                : "  \xc2\xb7  Not offered to your account";
                if (c->availability != hanabi::experiments::Availability::Live)
                    line += "  \xc2\xb7  not in Hanabi yet";
            }
            readout_line(ctx, parent, id++, line,
                         std::string("settings_labs_web_") + c->key, first);
            first = false;
        }
        help_line(ctx, parent, id++,
                  "These follow your agentcloud switch exactly, so there is no "
                  "second switch here to disagree with it.",
                  "settings_labs_web_help");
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
                     std::string("hanabi ") + hanabi::kVersion + "  \xc2\xb7  " +
                         hanabi::build_stamp(),
                     "settings_debug_build_value");
        readout_line(ctx, parent, 872,
                     app.backend_label.empty()
                         ? "Run against fixtures: the offline mock, which costs no network"
                         : "Backend: " + app.backend_label,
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
        const std::string line = std::string("hanabi ") + hanabi::kVersion + " (" +
                                 hanabi::build_stamp() + ")";
        readout_line(ctx, parent, 891, line, "settings_version_value", false);
        help_line(ctx, parent, 892,
                  "One string, because a bug report needs the version and the "
                  "commit together and nobody should have to assemble them.",
                  "settings_version_help");
        if (action_button(ctx, parent, 893, "Copy version", "settings_version_copy")) {
            hanabi::clipboard::set_text(line);
            app.raise_toast("Version copied", std::string(),
                            AppComponent::ToastUndo::None);
        }
    }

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
                ? "Switching closes conversation tabs and reloads the "
                  "catalog from the new backend. Drafts and held messages "
                  "stay with the endpoint they belong to, and this choice "
                  "comes back next launch."
                : app.backendSettings.endpoints.empty()
                      ? "No .settings.json was found, so Mock is what's on "
                        "offer. Add the file beside the app or at the repo "
                        "root to name an endpoint."
                      : "No .settings.json was found, so Mock and the "
                        "environment are what's on offer. Add the file "
                        "beside the app or at the repo root to name more "
                        "endpoints.",
            "settings_endpoint_note");
    }

    // Widths resolved from this frame's actual panel and active column.
    float active_panel_w_ = kPanelW;
    float active_col_w_ = 0.0f;

    Entity* pendingRowLine_ = nullptr;
    Entity* rowLine_ = nullptr;
    Entity* pendingRowParent_ = nullptr;
    float pendingTitleEnd_ = 0.0f;
    int cardRowAt_ = 0;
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

// The sidebar's host call. It reuses the sheet's own row builder, so a pane
// row looks and behaves the same in both places and there is one selection.
inline void render_settings_pane_list(UIContext<InputAction>& ctx,
                                      Entity& parent, AppComponent& app,
                                      float width, bool rail, float height) {
    SettingsSystem host;
    if (app.settingsPane.empty())
        app.settingsPane =
            cat::pane_info(
                cat::pane_from_slug(Settings::get().get_settings_pane()))
                .slug;
    cat::Focus none;
    none.zone = cat::Zone::Search;
    cat::Focus live;
    live.zone = static_cast<cat::Zone>(app.settingsFocusZone);
    live.index = app.settingsFocusIndex;
    // While a search is live the Nav zone indexes the RESULTS, not the
    // panes -- so the pane list must not read "Nav, 0" as its first row.
    // It did: after Down moved the caret to the first result, the sidebar
    // focused General's button, and Enter pressed THAT (select General)
    // right after the panel had revealed the result (select Notifications).
    // The button ran last and won, so search-and-Enter always landed on
    // General. No pane row is focused while searching.
    const bool searching = !cat::normalize_query(app.settingsQuery).empty();
    host.render_nav(ctx, parent, app, cat::pane_from_slug(app.settingsPane),
                    width, height, rail, searching ? none : live,
                    /*hosted=*/true);
    hosted_focus_anchor() = host.focusAnchor_;
}

}  // namespace ecs
