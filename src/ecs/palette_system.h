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
#include <array>
#include <cstdint>
#include <deque>
#include <set>
#include <string>
#include <vector>

#include "../entity_lookup.h"
#include "../keys.h"
#include "../core/palette_rank.h"
#include "../palette_rows.h"
#include "../settings.h"
#include "../ui/accessibility.h"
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
#include "keycap_row.h"
#include "keyboard_focus.h"
#include "numeric_text.h"
#include "plain_preview.h"
#include "sidebar_buckets.h"
#include "thread_actions.h"
#include "../core/surface_tabs.h"
#include "../ui/edged_field.h"
#include "../util/prof.h"
#include "ui_imports.h"

namespace ecs {

struct PaletteSystem : afterhours::System<UIContext<InputAction>> {
    static constexpr float kPanelW = 620.0f;
    static constexpr float kRowH = 38.0f;
    static constexpr std::size_t kVisible = 9;

    // One footer hint: its caps, then four points, then the 10pt muted word.
    // Three of those four are the shared row's trailing gap. Hints stand
    // ten apart, which the caller pays as a margin, since only it knows
    // which hint is last.
    static float hint_width(std::string_view caps, const char* label) {
        return keycap_row::width(caps) + (4.0f - keycap_row::kCapGap) +
               std::ceil(theme::text_px(label, theme::type::CAPTION));
    }
    static void render_hint(UIContext<InputAction>& ctx, Entity& parent, int id,
                            std::string_view caps, const char* label,
                            const std::string& name, float leading) {
        auto hint = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(hint_width(caps, label)),
                                         pixels(keycap_row::kCapH)})
                .with_margin(Margin{.left = pixels(leading)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(name));
        keycap_row::render(ctx, hint.ent(), 1, caps, name, true, 11, theme::header());
        div(ctx, mk(hint.ent(), 20),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{
                    pixels(std::ceil(theme::text_px(label, theme::type::CAPTION))),
                    pixels(16)})
                .with_margin(Margin{.left = pixels(4.0f - keycap_row::kCapGap)})
                .with_text_inset(0.0f, 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_render_layer(11)
                .with_debug_name(name + "_label"));
    }

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        hanabi::prof::Scope _sys("system.palette");
        auto* app = find_singleton<AppComponent>();
        auto* layout = find_singleton<LayoutComponent>();
        if (!app) return;
        const bool justOpened = app->paletteOpen && !wasOpen_;
        wasOpen_ = app->paletteOpen;
        if (!app->paletteOpen) {
            // The palette's rows name the whole archive while it's open.
            // They don't get to keep naming it after it closes.
            if (!cache_.empty() || !corpus_.empty()) {
                cache_.clear();
                cache_.shrink_to_fit();
                cacheKey_.reset();
                corpus_.clear();
            }
            context_ = {};
            contextCaptured_ = false;
            return;
        }
        if (justOpened) {
            focusFrames_ = 3;
            centerPending_ = true;
        }
        if (!contextCaptured_) {
            // The context the palette opened over, for the chord beside
            // each command. Frozen at the open on purpose: the palette
            // is modal, so the context can't honestly move under it,
            // and asking a frame would rebuild a map of names to learn
            // the same answer. paletteOpen reads false because the chord
            // worth printing is the one that reaches the command in the
            // app the palette is covering, not inside the palette.
            context_ = ecs::commands::keybinding_context(*app, layout);
            context_.set("paletteOpen", false);
            contextCaptured_ = true;
        }
        if (app->escape == EscapeIntent::ClosePalette) {
            // Escape backs out of a submenu before it closes the panel.
            if (app->palettePages.empty()) {
                close(*app);
            } else {
                app->palettePages.pop_back();
                app->paletteQuery.clear();
                app->paletteIndex = 0;
                app->paletteCursorId.clear();
                centerPending_ = true;
                focusFrames_ = 3;
            }
            return;
        }

        const std::vector<hanabi::palette::RankedRow>& rows = ranked(*app);
        // Selection follows identity; the index is derived each frame.
        int index = 0;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].row->id == app->paletteCursorId) index = static_cast<int>(i);
        if (app->arrow == ArrowIntent::Palette && !rows.empty()) {
            index = std::clamp(index + app->arrowDelta, 0,
                               static_cast<int>(rows.size()) - 1);
            app->paletteCursorId = rows[static_cast<std::size_t>(index)].row->id;
            centerPending_ = true;
        }
        app->paletteIndex = index;
        if (app->activate == ActivateIntent::Palette && !rows.empty()) {
            const auto row = *rows[static_cast<std::size_t>(index)].row;
            if (run(row, *app, layout)) {
                centerPending_ = true;
                focusFrames_ = 3;
            }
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
        const float pageH = app->palettePages.empty() ? 0.0f : 30.0f;
        const float panelH =
            noticeH + pageH + 52.0f + 1.0f + listH + 1.0f + 38.0f;
        // Centered on the WINDOW, like the reference's floating panel.
        // Centering on the content pane put it ~145pt right of the
        // reference at 1100 wide, which read as a different surface.
        (void)layout;
        float x = (sw - kPanelW) * 0.5f;
        x = std::clamp(x, 8.0f, std::max(8.0f, sw - kPanelW - 8.0f));
        // The top a fifth of the way down, clamped inside the window.
        // The old -18% of the panel had no source and drifted with height.
        const float y = std::clamp(sh * 0.2f, 8.0f,
                                   std::max(8.0f, sh - panelH - 8.0f));
        const hanabi::surface::Rect rect{x, y, std::min(kPanelW, sw - 16.0f), panelH};

        // No scrim: the reference palette floats over the visible
        // workspace. The pre-blended opaque scrim blacked out everything
        // but the traffic lights, so the app looked like it had vanished.
        // The backdrop stays as the click-to-dismiss target only.
        auto backdrop = button(ctx, mk(uiRoot, 8300),
                               hanabi::surface::scrim(sw, sh, 10)
                                   .with_transparent_bg()
                                   .with_custom_hover_bg(afterhours::colors::transparent())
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

        if (!app->palettePages.empty()) {
            // Where in the submenus the reader stands, in the parents'
            // own names. The footer says Escape goes back; this says
            // what back would mean.
            std::string trail;
            for (const auto& page : app->palettePages) {
                if (!trail.empty()) trail += "  \xe2\x80\xba  ";
                trail += page.title;
            }
            div(ctx, mk(panel.ent(), slot++),
                ComponentConfig{}
                    .with_label(trail)
                    .with_size(ComponentSize{pixels(rect.width - 28.0f), pixels(30)})
                    .with_margin(Margin{.left = pixels(14)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::CAPTION)
                    .with_alignment(TextAlignment::Left)
                    .with_render_layer(11)
                    .with_debug_name("palette_breadcrumb"));
        }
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
            app->palettePages.empty()
                ? std::string("Search Hanabi or start a session")
                : "Search " + app->palettePages.back().title,
            false);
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
            const auto& r = *rows[i].row;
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

                    .with_size(ComponentSize{pixels(16), pixels(20)})
                    .with_transparent_bg()
                    .with_on_draw_fg([glyph, selected](RectangleType rc) {
                        hanabi::icons::draw_at(
                            glyph, rc.x + rc.width * 0.5f,
                            rc.y + rc.height * 0.5f, 12.0f,
                            selected ? theme::accent() : theme::text_secondary());
                    })
                    .with_debug_name("palette_glyph"));
            // The title gives way to the chord rather than running under
            // it, with the sheet's eight points at least between them. A
            // chord nobody bound can be very long, so it still has a ceiling
            // and the caps clip inside their own column past it.
            const float rightW =
                r.chord.empty()
                    ? 96.0f
                    : std::clamp(keycap_row::width(r.chord) + 8.0f, 40.0f,
                                 std::max(40.0f, rect.width * 0.45f));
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
                ComponentConfig cfg = hanabi::ui::built_config(ComponentConfig{}
                    .with_label(r.title)
                    .with_size(ComponentSize{percent(1.0f), pixels(18)})
                    .with_transparent_bg()
                    .with_custom_text_color(r.destructive
                                                ? theme::destructive()
                                                : theme::text_primary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_render_layer(11)
                    .with_debug_name("palette_label_" + std::to_string(i)));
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
                // The shared keycap row, so a chord here is the same cap the
                // shortcuts sheet draws: 12 mono, five points either side,
                // radius four, three apart. This row used to hand-roll its
                // own at 10 proportional, sized by byte count.
                auto caps = div(ctx, mk(row.ent(), 3),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(rightW),
                                                 pixels(keycap_row::kCapH)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_align_items(AlignItems::Center)
                        .with_justify_content(JustifyContent::FlexEnd)
                        .with_transparent_bg()
                        .with_debug_name("palette_chord"));
                keycap_row::render(ctx, caps.ent(), 1, r.chord, "palette_keycap",
                                   true, 11, theme::header());
            } else {
                div(ctx, mk(row.ent(), 3),
                    ComponentConfig(r.opens.empty()
                                        ? hanabi::palette::kind_caption(r.kind)
                                        : std::string_view("\xe2\x80\xba"))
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
                if (run(picked, *app, layout)) {
                    centerPending_ = true;
                    focusFrames_ = 3;
                }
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
        // The count's digits take the code face at 10, because the library
        // has no tabular digits to ask the chrome face for; " of " and the
        // prefix hint stay proportional, since neither is a number. The
        // whole reading stays on the container, so a screen reader doesn't
        // get the fragments.
        const std::string shown = std::to_string(rows.size() > visible ? visible
                                                                       : rows.size());
        const std::string total = rows.size() > visible
                                      ? std::to_string(rows.size())
                                      : std::string();
        const std::string prefixes =
            app->paletteQuery.empty() && app->palettePages.empty()
                ? "> actions  term:  chat:  file:  site:"
                : "";
        const std::string reading =
            shown + (total.empty() ? "" : " of " + total) +
            (prefixes.empty() ? "" : "   " + prefixes);
        const char* escLabel = app->palettePages.empty() ? "close" : "back";
        const float hintsW = hint_width("Up Down", "move") + 10.0f +
                             hint_width("Return", "run") + 10.0f +
                             hint_width("Esc", escLabel);
        const float countW =
            std::max(40.0f, rect.width - 28.0f - hintsW - 8.0f);
        auto count = div(ctx, mk(footer.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(countW), pixels(16)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(11)
                .with_debug_name("palette_count"));
        hanabi::a11y::set_name(count.ent(), reading, hanabi::a11y::Role::None);
        {
            // The label this replaces drew five points in from the footer's
            // padding, so the count keeps that inset. The prefix hint is its
            // own label eight points after it, exactly as the sheet spells
            // it; numeric_text owns the run slots inside each row.
            const std::string tally =
                shown + (total.empty() ? "" : " of " + total);
            auto tallyRow = div(ctx, mk(count.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{
                        // The renderer rounds each run up.
                        pixels(std::ceil(numeric_text::width(
                                   tally, theme::type::CAPTION_PT)) +
                               2.0f),
                        pixels(16)})
                    .with_margin(Margin{.left = pixels(afterhours::ui::kTextInset)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(11)
                    .with_debug_name("palette_tally"));
            numeric_text::render(ctx, tallyRow.ent(), tally, 16.0f,
                                 theme::text_faint(), theme::type::CAPTION_PT,
                                 false, afterhours::colors::FontWeight::Regular,
                                 0.0f, false, 11);
            if (!prefixes.empty())
                div(ctx, mk(count.ent(), 2),
                    ComponentConfig{}
                        .with_label(prefixes)
                        .with_size(ComponentSize{
                            pixels(std::ceil(theme::text_px(prefixes,
                                                            theme::type::CAPTION))),
                            pixels(16)})
                        .with_margin(Margin{.left = pixels(8.0f)})
                        .with_text_inset(0.0f, 0.0f)
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_faint())
                        .with_font_size(theme::type::CAPTION)
                        .with_alignment(TextAlignment::Left)
                        .with_roundness(0.0f)
                        .with_render_layer(11)
                        .with_debug_name("palette_prefixes"));
        }
        // Real caps, where this used to be one plain 10pt string with the
        // arrows typed into it. The spacer between the count and the hints
        // is the footer's own arithmetic, so the hints stay at the trailing
        // edge whatever the count says.
        auto hints = div(ctx, mk(footer.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(hintsW), pixels(keycap_row::kCapH)})
                .with_margin(Margin{.left = pixels(8.0f)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(11)
                .with_debug_name("palette_hints"));
        render_hint(ctx, hints.ent(), 1, "Up Down", "move", "palette_hint_move", 0.0f);
        render_hint(ctx, hints.ent(), 2, "Return", "run", "palette_hint_run", 10.0f);
        render_hint(ctx, hints.ent(), 3, "Esc", escLabel, "palette_hint_close", 10.0f);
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
        app.palettePages.clear();
    }

    // Everything a corpus row read, and nothing the query decides. The
    // old cache put the query in this key, so each keystroke rescanned the
    // cold archive, re-sorted the catalog and remade 3,772 rows before
    // it scored any of them. The revisions cover the catalogs and Spaces;
    // the small lists ride whole, because an open tab, a renamed view or
    // a command that just became runnable changes a row and none of them
    // publishes a revision of its own. (The old key missed all three and
    // the visibility rules; it only looked fresh because typing rebuilt.)
    struct CorpusKey {
        std::uint64_t sessions = 0, children = 0;
        std::uint64_t cold = 0, coldChildren = 0;
        std::uint64_t spaces = 0, shortcuts = 0;
        bool subagentSidebarOpen = false;
        bool showAutomation = false;
        bool showHidden = false;
        bool spacesHold = false;
        std::string hidePattern;
        std::vector<hanabi::shortcuts::Command> commands;
        // The actions' own inputs, kept to what a frame can afford:
        // which commands with no menu row can act, the current thread
        // and one number for everything its menu read, and the
        // appearance the theme pages mark as current. Building the
        // verbs themselves here would put a menu build in every frame
        // the palette stands open.
        std::uint64_t extraCommands = 0;  // a bit an extra_commands() row
        std::string currentThread;
        std::uint64_t threadSignature = 0;
        std::string themeChoice, nextAppearance, accent, highlight;
        std::vector<std::string> openTabs;
        std::vector<std::array<std::string, 3>> shelves;  // id, name, query
        bool operator==(const CorpusKey&) const = default;
    };
    static CorpusKey corpus_key(AppComponent& app) {
        CorpusKey key;
        key.sessions = app.sessionCatalogRevision;
        key.children = app.subagentCatalogRevision;
        key.cold = app.coldSessions.generation();
        key.coldChildren = app.coldChildren.generation();
        key.spaces = app.spacesRevision;
        key.shortcuts = Settings::get().shortcut_revision();
        key.subagentSidebarOpen = app.subagentSidebarOpen;
        key.showAutomation = app.showAutomation;
        key.showHidden = Settings::get().get_show_hidden_sessions();
        key.spacesHold = spaces_hold_data(app);
        key.hidePattern = Settings::get().get_hide_sessions_matching();
        key.commands = hanabi::menu_catalog::palette_commands([](auto c) {
            return menubar_command_enabled(static_cast<int>(c));
        });
        for (std::size_t i = 0;
             i < hanabi::keybindings::extra_commands().size(); ++i)
            if (ecs::commands::extra_available(
                    hanabi::keybindings::extra_commands()[i].id, app))
                key.extraCommands |= 1ULL << i;
        key.currentThread = ecs::commands::conversation_on_screen(app);
        if (!key.currentThread.empty())
            key.threadSignature = thread_actions::signature(
                app, key.currentThread, app.selectedRowGroupKey);
        key.themeChoice = app.themeChoice;
        key.nextAppearance = theme_apply::next_appearance(app.themeChoice);
        key.accent = theme::accent_choice();
        key.highlight = theme::highlight_choice();
        for (const auto& ref : hanabi::entities_with<Tab>())
            key.openTabs.push_back(ref->get<Tab>().sessionId);
        std::sort(key.openTabs.begin(), key.openTabs.end());
        key.openTabs.erase(
            std::unique(key.openTabs.begin(), key.openTabs.end()),
            key.openTabs.end());
        const auto& shelves = Settings::get().saved_views().shelves();
        key.shelves.reserve(shelves.size());
        for (const auto& v : shelves)
            key.shelves.push_back({v.id, v.name, v.query});
        return key;
    }

    struct ResultKey {
        std::size_t corpusRebuilds = 0;
        std::string query;
        std::string page;
        std::string trackerBaseUrl;
        bool operator==(const ResultKey&) const = default;
    };
    const std::vector<hanabi::palette::RankedRow>& ranked(AppComponent& app) {
        const CorpusKey key = corpus_key(app);
        const auto& candidates = corpus_.get(key, [&] {
            hanabi::prof::Scope _corpus("palette.corpus");
            return build_corpus(app, key, context_);
        });
        const ResultKey result{corpus_.rebuilds(), app.paletteQuery,
                               app.palettePages.empty()
                                   ? std::string()
                                   : app.palettePages.back().id,
                               app.trackerBaseUrl};
        if (cacheKey_ && *cacheKey_ == result) return cache_;
        cacheKey_ = result;
        cache_ = rank_query(candidates, app);
        return cache_;
    }

    // The synthetic rows are the query's own, so they are made here rather
    // than held in the corpus.
    std::vector<hanabi::palette::RankedRow> rank_query(
        const std::vector<hanabi::palette::Candidate>& candidates,
        AppComponent& app) {
        using namespace hanabi::palette;
        hanabi::prof::Scope _rank("palette.rank");
        hanabi::prof::tick("palette.queries");
        const bool typed =
            app.paletteQuery.find_first_not_of(" \t") != std::string::npos;
        start_.reset();
        link_.reset();
        {
            Row r;
            r.kind = Kind::NewSession;
            r.id = typed ? "start" : "new";
            r.title = typed ? "Start session: " + app.paletteQuery
                            : "New conversation";
            r.detail = typed ? "Hanabi" : "";
            r.source = -1;
            start_ = r;
        }
        if (const auto typedLink = typed_link(app.paletteQuery);
            typedLink && !app.trackerBaseUrl.empty()) {
            Row r;
            r.kind = Kind::Link;
            const std::string name =
                std::string(1, typedLink->first) + typedLink->second;
            const std::string url =
                app.trackerBaseUrl +
                (app.trackerBaseUrl.back() == '/' ? "" : "/") + name;
            r.id = "link:" + url;
            r.title = "Open " + name;
            r.detail = url;
            r.source = -2;
            link_ = r;
        }
        return rank_prepared_refs(
            candidates, app.paletteQuery, start_ ? &*start_ : nullptr,
            link_ ? &*link_ : nullptr,
            app.palettePages.empty() ? std::string_view()
                                     : std::string_view(app.palettePages.back().id));
    }

    template <typename Row>
    static std::string status_detail(const Row& s) {
        if (model::is_archived(s)) return "archived";
        if (model::in_blocked_view(s)) return "blocked";
        if (model::in_review_view(s)) return "waiting on you";
        if (s.state == api::ThreadState::Running ||
            s.state == api::ThreadState::Working)
            return "running";
        return plain_preview(s.preview);
    }

    // Every action, from the three lists that already own them. The
    // keybinding registry is the command list -- menu commands in menu
    // order, then the ones with no menu row -- and its chord_for says
    // which chord reaches each command in the context the palette
    // opened over, so a reader's rule is what the row prints. The
    // current thread's verbs are the row menu's own items, children
    // and all, and the theme pages read the preset and swatch tables.
    // Nothing here is a second list of anything.
    static std::vector<std::pair<hanabi::palette::Row, bool>> action_rows(
        AppComponent& app, const CorpusKey& key,
        const hanabi::keybindings::Context& context) {
        using namespace hanabi::palette;
        namespace kb = hanabi::keybindings;
        const std::string arrow = " \xe2\x80\xba ";
        std::vector<std::pair<Row, bool>> out;
        const auto add = [&](Row&& row, bool typedOnly = false) {
            out.emplace_back(std::move(row), typedOnly);
        };
        const auto base = [](std::string id, std::string title,
                             std::string detail, std::string page = "") {
            Row r;
            r.kind = Kind::Command;
            r.id = std::move(id);
            r.title = std::move(title);
            r.detail = std::move(detail);
            r.page = std::move(page);
            return r;
        };

        // The current thread first: it's the one contextual thing in
        // the list, and burying it under sixty app commands would make
        // the reader type for the verb they opened the palette for.
        // Disabled rows and hairlines drop, the palette's standing rule
        // that a command with no current target is absent.
        if (!key.currentThread.empty()) {
            const auto items = thread_actions::items_for(
                app, key.currentThread, app.selectedRowGroupKey);
            const auto* summary = app.find_summary(key.currentThread);
            const std::string name =
                summary != nullptr
                    ? std::string(model::display_title_without_hide_prefix(
                          summary->title))
                    : std::string();
            bool any = false;
            for (const auto& item : items)
                any = any || (!item.separator && !item.disabled);
            if (any) {
                Row root = base("page:current-thread", "Current Thread", name);
                root.opens = ecs::commands::kCurrentThreadPage;
                root.trail = {{ecs::commands::kCurrentThreadPage,
                               "Current Thread"}};
                root.keywords = "current thread conversation actions " + name;
                add(std::move(root));
                for (const auto& item : items) {
                    if (item.separator || item.disabled) continue;
                    std::vector<const hanabi::surface::MenuLeaf*> leaves;
                    for (const auto& leaf : item.children)
                        if (!leaf.separator && !leaf.disabled)
                            leaves.push_back(&leaf);
                    if (!item.children.empty() && leaves.empty()) continue;
                    if (leaves.empty()) {
                        Row r = base("thread-action:" + item.action_id,
                                     item.label, "Current Thread",
                                     ecs::commands::kCurrentThreadPage);
                        r.keywords = "current thread " + item.label + " " + name;
                        r.destructive = item.destructive;
                        add(std::move(r));
                        continue;
                    }
                    const std::string page =
                        std::string(ecs::commands::kCurrentThreadPage) + "/" +
                        item.action_id;
                    Row parent = base("page:" + page, item.label,
                                      "Current Thread",
                                      ecs::commands::kCurrentThreadPage);
                    parent.opens = page;
                    parent.trail = {{ecs::commands::kCurrentThreadPage,
                                     "Current Thread"},
                                    {page, item.label}};
                    parent.keywords = "current thread " + item.label + " " + name;
                    add(std::move(parent));
                    for (const auto* leaf : leaves) {
                        Row r = base("thread-action:" + leaf->action_id,
                                     leaf->label,
                                     "Current Thread" + arrow + item.label,
                                     page);
                        r.keywords = "current thread " + item.label + " " +
                                     leaf->label + " " + name;
                        r.destructive = leaf->destructive;
                        add(std::move(r));
                    }
                }
            }
        }

        const kb::Registry registry =
            kb::build(Settings::get().get_shortcuts(),
                      Settings::get().keybinding_rules());
        const auto chordText = [&](const kb::CommandInfo& info) {
            if (info.menu &&
                !Settings::get().get_shortcut_enabled(*info.menu))
                return std::string();
            const auto chord = registry.chord_for(info.id, context);
            return chord ? hanabi::shortcuts::display(*chord) : std::string();
        };
        // Menu commands in menu order, enabled ones only, as before --
        // but named and chorded by the registry now, so a rule that
        // moved a chord is what the row says.
        for (const auto command : key.commands) {
            const auto& item = hanabi::shortcuts::definition(command);
            const auto* info = kb::find_command(registry.commands, item.key);
            if (info == nullptr) continue;
            Row r = base("cmd:" + info->id, info->title,
                         hanabi::menu_catalog::path_of(command));
            r.keywords = info->title + " " + info->id + " " + info->section;
            r.chord = chordText(*info);
            add(std::move(r),
                command == hanabi::shortcuts::Command::NewTask);
        }
        for (std::size_t at = 0; at < kb::extra_commands().size(); ++at) {
            if ((key.extraCommands & (1ULL << at)) == 0) continue;
            const auto* found =
                kb::find_command(registry.commands, kb::extra_commands()[at].id);
            if (found == nullptr) continue;
            const auto& info = *found;
            std::string detail = info.section;
            if (info.id == "cycle_appearance") {
                const auto label = [](const std::string& choice) {
                    const auto* preset =
                        hanabi::theme_presets::find(choice);
                    return preset != nullptr ? std::string(preset->label)
                                             : std::string("System");
                };
                detail = "Appearance" + arrow + label(key.themeChoice) +
                         " to " + label(key.nextAppearance);
            }
            Row r = base("cmd:" + info.id, info.title, detail);
            r.keywords = info.title + " " + info.id + " " + info.section +
                         " keybinding command shortcut";
            r.chord = chordText(info);
            if (info.id == "select_theme") {
                r.opens = ecs::commands::kThemePage;
                r.trail = {{ecs::commands::kThemePage, "Change Theme"}};
            }
            if (info.id == "toggle_theme_editor") {
                r.opens = ecs::commands::kThemeEditorPage;
                r.trail = {{ecs::commands::kThemeEditorPage, "Theme Editor"}};
            }
            add(std::move(r));
        }

        // Change Theme, with its light and dark halves. The current
        // choice stays listed and says so: searching for the theme
        // you're already wearing and finding nothing would read as the
        // palette not having it.
        {
            const std::string page = ecs::commands::kThemePage;
            Row system = base("theme:system", "System",
                              std::string("Change Theme") +
                                  (key.themeChoice == "system"
                                       ? " \xc2\xb7 current" : ""),
                              page);
            system.keywords = "theme appearance system follow os";
            add(std::move(system));
            for (const bool dark : {false, true}) {
                const std::string half = dark ? "Dark" : "Light";
                const std::string halfPage = page + (dark ? "/dark" : "/light");
                Row parent = base("page:" + halfPage, half + " Themes",
                                  "Change Theme", page);
                parent.opens = halfPage;
                parent.trail = {{page, "Change Theme"},
                                {halfPage, half + " Themes"}};
                parent.keywords = "theme appearance " + half;
                add(std::move(parent));
                for (const auto& preset : hanabi::theme_presets::kPresets) {
                    if (theme::preset_is_dark(preset.key) != dark) continue;
                    Row r = base(
                        std::string("theme:") + preset.key, preset.label,
                        "Change Theme" + arrow + half +
                            (key.themeChoice == preset.key
                                 ? " \xc2\xb7 current" : ""),
                        halfPage);
                    r.keywords = std::string("theme appearance ") + half +
                                 " " + preset.label + " " + preset.key;
                    add(std::move(r));
                }
            }
        }
        // The theme editor: the two editable colours Settings offers,
        // as pages of named swatches. Same tables, same setters.
        {
            const std::string page = ecs::commands::kThemeEditorPage;
            struct Token {
                const char* slug;
                const char* title;
                const theme::Swatch* swatches;
                std::size_t count;
                const std::string* current;
            };
            for (const Token token :
                 {Token{"accent", "Accent", theme::kAccentSwatches,
                        std::size(theme::kAccentSwatches), &key.accent},
                  Token{"highlight", "Find Highlight",
                        theme::kHighlightSwatches,
                        std::size(theme::kHighlightSwatches), &key.highlight}}) {
                const std::string tokenPage = page + "/" + token.slug;
                Row parent = base("page:" + tokenPage, token.title,
                                  "Theme Editor", page);
                parent.opens = tokenPage;
                parent.trail = {{page, "Theme Editor"},
                                {tokenPage, token.title}};
                parent.keywords =
                    std::string("theme editor colour color ") + token.title;
                add(std::move(parent));
                std::vector<std::pair<std::string, std::string>> choices{
                    {theme::kDefaultChoice, "Default"}};
                for (std::size_t i = 0; i < token.count; ++i)
                    choices.emplace_back(token.swatches[i].key,
                                         token.swatches[i].label);
                for (const auto& [choice, label] : choices) {
                    Row r = base(
                        std::string("theme-") + token.slug + ":" + choice,
                        label,
                        "Theme Editor" + arrow + token.title +
                            (*token.current == choice
                                 ? " \xc2\xb7 current" : ""),
                        tokenPage);
                    r.keywords = std::string("theme editor colour color ") +
                                 token.title + " " + label;
                    add(std::move(r));
                }
            }
        }
        return out;
    }

    static std::vector<hanabi::palette::Candidate> build_corpus(
        AppComponent& app, const CorpusKey& key,
        const hanabi::keybindings::Context& context) {
        using namespace hanabi::palette;
        std::vector<Candidate> rows;
        rows.reserve(app.catalog_size() + 512);
        int source = 0;
        const auto add = [&](Row&& row, bool typed_only = false) {
            rows.push_back(prepare(std::move(row), typed_only));
        };
        for (auto& [row, typedOnly] : action_rows(app, key, context)) {
            row.source = source++;
            add(std::move(row), typedOnly);
        }
        // The key already sorted and deduped them.
        const auto is_tab = [&](std::string_view id) {
            return std::binary_search(key.openTabs.begin(), key.openTabs.end(),
                                      id);
        };
        model::VisibilityRules rules;
        rules.showHidden = key.showHidden;
        rules.hidePattern = key.hidePattern;
        rules.showAutomation = key.showAutomation;
        // Sessions as the rows they'll become, plus the three facts the
        // order reads. The archived half comes off packed probes: an
        // open used to unpack and copy the whole archive to learn its
        // titles, which at the real catalog is most of what ⌘K cost.
        struct CorpusSession {
            std::string id;
            std::int64_t updated_at = 0;
            std::int64_t created_at = 0;
            bool starred = false;
            Row row;
        };
        std::vector<CorpusSession> sessions;
        sessions.reserve(app.catalog_size());
        const auto take_session = [&](const auto& s) {
            if (s.title.empty() || !model::sidebar_visible(s, rules)) return;
            CorpusSession c;
            c.id = s.id;
            c.updated_at = s.updated_at;
            c.created_at = s.created_at;
            c.starred = s.starred;
            const bool tab = is_tab(c.id);
            c.row.kind = tab ? Kind::Tab : Kind::Thread;
            c.row.id = (tab ? "tab:" : "thread:") + c.id;
            c.row.title = std::string(
                model::display_title_without_hide_prefix(s.title));
            c.row.detail = status_detail(s);
            sessions.push_back(std::move(c));
        };
        for (const auto& s : app.sessions) take_session(s);
        app.coldSessions.scan_packed([&](std::string_view packed) {
            take_session(api::catalog_packed::probe(packed));
        });
        // An index, not the rows: sorting the sessions themselves
        // moved five strings a swap for the whole archive.
        std::vector<std::uint32_t> session_order(sessions.size());
        for (std::size_t i = 0; i < sessions.size(); ++i)
            session_order[i] = static_cast<std::uint32_t>(i);
        std::sort(session_order.begin(), session_order.end(),
                  [&](std::uint32_t a, std::uint32_t b) {
                      return model::sidebar_before(&sessions[a], &sessions[b]);
                  });
        hanabi::prof::tick("palette.candidates", sessions.size());
        for (const std::uint32_t i : session_order) {
            sessions[i].row.source = source++;
            add(std::move(sessions[i].row));
        }
        {
            // Children in catalog order, both halves. The archived half
            // only joins while the sub-agent list is open, which is the
            // same condition that admitted a child at all; an open tab
            // comes back by name instead of by scan.
            struct CorpusKid {
                int catalog_order = 0;
                Row row;
            };
            std::vector<CorpusKid> kids;
            const auto take_kid = [&](const auto& s) {
                const bool tab = is_tab(s.id);
                if (!key.subagentSidebarOpen && !tab) return;
                if (s.title.empty() || model::is_hidden_session(s, rules))
                    return;
                CorpusKid k;
                k.catalog_order = s.catalog_order;
                k.row.kind = tab ? Kind::Tab : Kind::Child;
                k.row.id = (tab ? "tab:" : "child:") + std::string(s.id);
                k.row.title = s.title;
                const auto* parent = app.find_summary(std::string(s.parent_id));
                k.row.detail = "Sub-agent of " +
                               (parent != nullptr ? parent->title
                                                  : std::string("a thread"));
                kids.push_back(std::move(k));
            };
            // Catalog order decides, so the rows are made first and the
            // source stamped after the sort, as before.
            std::vector<std::pair<int, std::size_t>> order;
            const auto collect = [&](const auto& s) {
                const std::size_t before = kids.size();
                take_kid(s);
                if (kids.size() != before)
                    order.emplace_back(s.catalog_order, before);
            };
            for (const auto& s : app.subagentSessions) collect(s);
            if (key.subagentSidebarOpen)
                app.coldChildren.scan_packed([&](std::string_view packed) {
                    collect(api::catalog_packed::probe(packed));
                });
            else
                for (const std::string& id : key.openTabs)
                    if (const auto row = app.coldChildren.find(id))
                        collect(*row);
            std::stable_sort(order.begin(), order.end(),
                             [](const auto& a, const auto& b) {
                                 return a.first < b.first;
                             });
            for (const auto& [at, i] : order) {
                (void)at;
                kids[i].row.source = source++;
                add(std::move(kids[i].row));
            }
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
            add(std::move(r));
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
            add(std::move(r));
        }
        for (const auto& [id, name, query] : key.shelves) {
            if (id == "spaces" && !key.spacesHold) continue;
            Row r;
            r.kind = Kind::View;
            r.id = "view:" + id;
            r.title = name;
            r.detail = "Sidebar";
            r.keywords = query;
            r.source = source++;
            add(std::move(r));
        }
        for (const auto& sp : app.spaces) {
            if (sp.name.empty()) continue;
            Row r;
            r.kind = Kind::Space;
            r.id = "space:" + sp.id;
            r.title = sp.name;
            r.keywords = "go to space switch jump";
            r.source = source++;
            add(std::move(r));
        }
        hanabi::prof::tick("palette.corpus_rebuilds");
        hanabi::prof::tick("palette.corpus_rows", rows.size());
        return rows;
    }

    // True when the pick walked into a submenu and the panel stays up.
    static bool run(const hanabi::palette::Row& row, AppComponent& app,
                    LayoutComponent* layout) {
        if (!row.opens.empty()) {
            app.palettePages.clear();
            for (const auto& [id, title] : row.trail)
                app.palettePages.push_back({id, title});
            if (app.palettePages.empty())
                app.palettePages.push_back({row.opens, row.title});
            app.paletteQuery.clear();
            app.paletteIndex = 0;
            app.paletteCursorId.clear();
            return true;
        }
        const std::string id = row.id;
        const std::string query = app.paletteQuery;
        const std::string currentThread =
            ecs::commands::conversation_on_screen(app);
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
            app.request_kickoff(std::move(message), false);
        } else if (const auto v = after("cmd:"); !v.empty()) {
            if (const auto* info = hanabi::keybindings::find_command(
                    hanabi::keybindings::all_commands(), v))
                (void)ecs::commands::run_registered(*info, app, layout);
        } else if (const auto v = after("thread-action:"); !v.empty()) {
            (void)thread_actions::run(app, currentThread,
                                      app.selectedRowGroupKey, v);
        } else if (const auto v = after("theme-accent:"); !v.empty()) {
            theme_apply::accent(v);
        } else if (const auto v = after("theme-highlight:"); !v.empty()) {
            theme_apply::highlight(v);
        } else if (const auto v = after("theme:"); !v.empty()) {
            theme_apply::theme(app, v);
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
            ecs::commands::select_view(app, layout, v);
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
                    return false;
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
        return false;
    }

    hanabi::keybindings::Context context_;
    bool contextCaptured_ = false;
    bool wasOpen_ = false;
    bool centerPending_ = false;
    int focusFrames_ = 0;
    hanabi::palette::Corpus<CorpusKey> corpus_;
    std::optional<ResultKey> cacheKey_;
    std::vector<hanabi::palette::RankedRow> cache_;
    // The synthetics the ranked references may point at.
    std::optional<hanabi::palette::Row> start_, link_;
};

}  // namespace ecs
