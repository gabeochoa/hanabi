#pragma once

// The pieces every catalog board draws with, so a thread row in the roster
// and a thread row in a Space can't drift into two designs. Paint comes
// from the theme's own roles and the geometry from the reference's preview
// tokens: 34pt rows, a 16pt mark slot 6pt from the title, 6pt row radius,
// 12pt section work and 16pt headings. Nothing here decides membership --
// ui/catalog_boards.h already did, and a helper that filtered again would
// be a second opinion about what a board holds.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>

#include "../ui/accessibility.h"
#include "../ui/icons.h"
#include "../ui/secondary_surface.h"
#include "../ui/status_mark.h"
#include "../util/capture_clock.h"
#include "catalog_board_data.h"
#include "components.h"
#include "scroll_keep.h"
#include "ui_imports.h"

namespace ecs::board_ui {

inline constexpr float kRowH = 34.0f;
inline constexpr float kPad = 16.0f;
inline constexpr float kHeaderH = 40.0f;

inline void label(UIContext<InputAction>& ctx, Entity& parent, int id,
                  const std::string& text, float w, float h,
                  theme::Color ink, float size, const std::string& dbg,
                  TextAlignment align = TextAlignment::Left,
                  bool emphasis = false, int layer = 0) {
    ComponentConfig cfg = hanabi::ui::built_config(ComponentConfig{}
        .with_label(text)
        .with_size(ComponentSize{pixels(std::max(8.0f, w)), pixels(h)})
        .with_transparent_bg()
        .with_custom_text_color(ink)
        .with_font_size(size)
        .with_alignment(align)
        .with_text_overflow(TextOverflow::Ellipsis)
        .with_roundness(0.0f)
        .with_debug_name(dbg));
    if (emphasis) cfg.with_font_weight(theme::type::EMPHASIS);
    if (layer != 0) cfg.with_render_layer(layer);
    div(ctx, mk(parent, id), cfg);
}

inline bool text_button(UIContext<InputAction>& ctx, Entity& parent, int id,
                        const std::string& text, float w, const std::string& dbg,
                        bool primary = false, bool enabled = true,
                        int layer = 0) {
    hanabi::control::State state;
    state.disabled = !enabled;
    auto b = button(ctx, mk(parent, id),
        hanabi::surface::action_button(w, primary, layer, state)
            .with_label(text)
            .with_font_size(theme::type::CHROME_BODY)
            .with_alignment(TextAlignment::Center)
            .with_justify_content(JustifyContent::Center)
            .with_debug_name(dbg));
    hanabi::a11y::set_name(b.ent(), text);
    return enabled && static_cast<bool>(b);
}

// The pane itself: the filed canvas, one heading band, and whatever body the
// caller puts under it. `detail` sits beside the title in muted ink, which
// is where a count belongs -- a second line for "3 chats" would spend a row
// of the board on its own size.
inline Entity& pane(UIContext<InputAction>& ctx, Entity& parent, int id,
                    float paneW, float paneH, const std::string& title,
                    const std::string& detail, const char* dbg) {
    auto wrap = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(paneH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_custom_background(theme::panel_bg())
            .with_roundness(0.0f)
            .with_debug_name(dbg));
    auto head = div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(kHeaderH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(kPad), .right = pixels(kPad)})
            .with_transparent_bg()
            .with_debug_name(std::string(dbg) + "_head"));
    const bool showDetail = !detail.empty() && paneW >= 280.0f;
    const float titleW = std::max(12.0f, std::min(
        paneW - 2.0f * kPad - (showDetail ? 220.0f : 0.0f),
        std::max(80.0f, theme::text_px(title, theme::type::HEADING) + 12.0f)));
    label(ctx, head.ent(), 1, title, titleW, 24.0f, theme::text_primary(),
          theme::type::HEADING, std::string(dbg) + "_title",
          TextAlignment::Left, true);
    if (showDetail)
        label(ctx, head.ent(), 2, detail,
              std::max(40.0f, paneW - 2.0f * kPad - titleW - 8.0f), 18.0f,
              theme::text_faint(), theme::type::CHROME_BODY,
              std::string(dbg) + "_detail");
    return wrap.ent();
}

// A sentence where a board would be, for a tab restored into a catalog that
// no longer holds what it named. Entrances check the data first, so this is
// never how a reader first meets a board.
inline void note(UIContext<InputAction>& ctx, Entity& parent, int id,
                 const std::string& text, float w, const std::string& dbg) {
    auto row = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(w), pixels(44)})
            .with_padding(Padding{.left = pixels(kPad), .right = pixels(kPad),
                                  .top = pixels(8)})
            .with_transparent_bg()
            .with_debug_name(dbg + "_row"));
    label(ctx, row.ent(), 1, text, w - 2.0f * kPad, 36.0f, theme::text_faint(),
          theme::type::CHROME_BODY, dbg);
}


// A real empty state, shared by boards, digests and Home: what isn't
// here, why it would be, and the one useful move when there is one.
// The words size to the pane they got, so a narrow board wraps its
// explanation instead of clipping a fixed 360pt sentence.
inline bool empty_state(UIContext<InputAction>& ctx, Entity& parent, int id,
                        float w, float h, const std::string& icon,
                        const std::string& title, const std::string& detail,
                        const std::string& dbg,
                        const std::string& action = "") {
    const float colW = std::clamp(w - 32.0f, 24.0f, 420.0f);
    const float detailLines = std::max(
        1.0f, std::ceil(theme::text_px(detail, theme::type::CHROME_BODY) /
                          std::max(24.0f, colW)));
    auto col = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(w), pixels(std::max(80.0f, h))})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(dbg));
    div(ctx, mk(col.ent(), 1),
        ComponentConfig{}
            .with_label(" ")
            .with_size(ComponentSize{pixels(46), pixels(46)})
            .with_custom_background(theme::chrome::raised())
            .with_roundness(0.5f)
            .with_margin(Margin{.bottom = pixels(14)})
            .with_on_draw_fg([icon](RectangleType r) {
                const float cx = r.x + r.width * 0.5f;
                const float cy = r.y + r.height * 0.5f;
                if (icon == "check") {
                    const theme::Color c = theme::text_faint();
                    afterhours::draw_line_ex({cx - 8, cy}, {cx - 2, cy + 6}, 2.2f, c);
                    afterhours::draw_line_ex({cx - 2, cy + 6}, {cx + 9, cy - 6}, 2.2f, c);
                } else {
                    hanabi::icons::draw_at(icon, cx, cy, 18.0f, theme::text_faint());
                }
            })
            .with_debug_name(dbg + "_glyph"));
    div(ctx, mk(col.ent(), 2),
        ComponentConfig{}
            .with_label(title)
            .with_size(ComponentSize{pixels(colW), pixels(24)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::HEADING)
            .with_font_weight(theme::type::EMPHASIS)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_alignment(TextAlignment::Center)
            .with_roundness(0.0f)
            .with_debug_name(dbg + "_title"));
    div(ctx, mk(col.ent(), 3),
        ComponentConfig{}
            .with_label(detail)
            .with_size(ComponentSize{pixels(colW), pixels(18.0f * detailLines + 6.0f)})
            .with_margin(Margin{.top = pixels(6)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::CHROME_BODY)
            .with_text_overflow(TextOverflow::Wrap)
            .with_alignment(TextAlignment::Center)
            .with_roundness(0.0f)
            .with_debug_name(dbg + "_detail"));
    if (action.empty()) return false;
    div(ctx, mk(col.ent(), 4),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(1), pixels(14)})
            .with_transparent_bg()
            .with_debug_name(dbg + "_action_gap"));
    return text_button(ctx, col.ent(), 5, action,
                       std::min(colW, 190.0f), dbg + "_action", true);
}

inline void section(UIContext<InputAction>& ctx, Entity& parent, int id,
                    const std::string& title, float w, const std::string& dbg) {
    std::string shown = title;
    for (char& c : shown)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    auto head = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(w), pixels(kRowH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(8), .right = pixels(8)})
            .with_custom_background(theme::over_opacity(
                theme::roles().tab_ink, theme::panel_bg(), 0.05))
            .with_roundness(0.0f)
            .with_debug_name(dbg));
    label(ctx, head.ent(), 1, shown, w - 16.0f, 18.0f, theme::text_secondary(),
          theme::type::CHROME_BODY, dbg + "_label", TextAlignment::Left, true);
    hanabi::a11y::set_name(head.ent(), title, hanabi::a11y::Role::Heading);
}

// Which slice of a fixed-pitch list is worth building, with spacers standing
// in for the rest so the scroller's extent is the whole list's. The sidebar
// learned this the expensive way: a box held by four thousand threads should
// cost the rows on screen.
struct Window {
    std::size_t first = 0;
    std::size_t last = 0;
};

inline Window window_for(Entity& scroll, std::size_t count, float rowH,
                         float viewH) {
    if (count == 0 || rowH <= 0.0f) return {};
    float offset = 0.0f, target = 0.0f;
    if (scroll.has<afterhours::ui::HasScrollView>()) {
        const auto& sv = scroll.get<afterhours::ui::HasScrollView>();
        const float content = static_cast<float>(count) * rowH;
        offset = std::clamp(sv.scroll_offset.y, 0.0f,
                            std::max(0.0f, content - viewH));
        // Cover where the easing is headed as well as where it is, bounded,
        // or a fling across the list builds the list.
        target = std::clamp(sv.scroll_target.y, offset - 12.0f * rowH,
                            offset + 12.0f * rowH);
        target = std::clamp(target, 0.0f, std::max(0.0f, content - viewH));
    }
    if (viewH <= 0.0f) return {0, std::min<std::size_t>(count, 60)};
    const float top = std::min(offset, target);
    const float bottom = std::max(offset, target) + viewH;
    Window w;
    w.first = std::min(count - 1,
                       static_cast<std::size_t>(std::max(0.0f, top) / rowH));
    w.last = std::min(
        count, static_cast<std::size_t>(std::ceil(std::max(0.0f, bottom) / rowH)) + 1);
    if (w.last < w.first) w.last = w.first;
    return w;
}

inline void spacer(UIContext<InputAction>& ctx, Entity& parent, int id,
                   std::size_t rows, float rowH, const char* dbg) {
    if (rows == 0) return;
    div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f),
                                     pixels(static_cast<float>(rows) * rowH)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(dbg));
}

inline Entity& scroller(UIContext<InputAction>& ctx, Entity& parent, int id,
                        float w, float h, const char* dbg,
                        hanabi::ui::ScrollMemory* memory = nullptr,
                        int memoryKey = 0, float inset = kPad) {
    auto scroll = div(ctx, mk(parent, id),
        preset::ScrollPanel()
            .with_size(ComponentSize{pixels(w), pixels(std::max(40.0f, h))})
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.left = pixels(inset)})
            .with_transparent_bg()
            .with_debug_name(dbg));
    hanabi::apply_scroll_prefs(scroll.ent());
    if (memory != nullptr) keep_scroll_place(scroll.ent(), *memory, memoryKey);
    return scroll.ent();
}

inline int memory_key(std::string_view id) {
    std::size_t h = std::hash<std::string_view>{}(id);
    return static_cast<int>(h & 0x3fffffffU);
}

// One thread, as a row a reader can open. The mark is the sidebar's own
// picture, the words beside the title are the board model's, and the age
// keeps the sidebar's ladder, so three surfaces can't describe one thread
// three ways. Returns true on the press; the caller decides where opening
// lands, because a roster row and a Space chat don't land in the same place.
inline bool thread_row(UIContext<InputAction>& ctx, Entity& parent, int id,
                       const api::SessionSummary& s,
                       const hanabi::boards::Options& options, float w,
                       const std::string& dbg, float indent = 0.0f,
                       const std::string& trailing = {}, int layer = 0) {
    auto row = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(w), pixels(kRowH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(8.0f + indent),
                                  .right = pixels(8)})
            .with_transparent_bg()
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_corner_radius(theme::radius::kCatalogRow)
            .with_render_layer(layer)
            .with_debug_name(dbg));
    row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    const std::string words = hanabi::boards::status_words(s, options);
    hanabi::a11y::set_name(row.ent(), s.title + ", " + words,
                           hanabi::a11y::Role::Row);
    const auto glyph = model::status_glyph(s);
    const bool failed = s.tag == api::ThreadTag::Failed || s.status == "failed";
    div(ctx, mk(row.ent(), 1),
        ComponentConfig{}
            .with_label(" ")
            .with_size(ComponentSize{pixels(16), pixels(18)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(layer)
            .with_on_draw_fg([glyph, failed](RectangleType r) {
                hanabi::status_mark::draw(r, glyph, theme::panel_bg(), failed);
            })
            .with_debug_name(dbg + "_mark"));
    const std::string age = trailing.empty()
                                ? model::sidebar_age(s.updated_at,
                                                     capture_clock::inbox_now())
                                : trailing;
    const float ageW = age.empty() || w - indent < 190.0f ? 0.0f : 56.0f;
    const float wordsW = w > 420.0f ? 150.0f : 0.0f;
    const float titleW = std::max(
        12.0f, w - 16.0f - indent - 16.0f - 6.0f - wordsW - ageW);
    div(ctx, mk(row.ent(), 7),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(6), pixels(1)})
            .with_transparent_bg()
            .with_debug_name(dbg + "_gap"));
    label(ctx, row.ent(), 2,
          std::string(model::display_title_without_hide_prefix(s.title)), titleW,
          18.0f, theme::text_primary(), theme::type::CHROME_BODY, dbg + "_title",
          TextAlignment::Left, false, layer);
    if (wordsW > 0.0f)
        label(ctx, row.ent(), 3, words, wordsW, 16.0f, theme::text_faint(),
              theme::type::CAPTION, dbg + "_status", TextAlignment::Left, false,
              layer);
    if (!age.empty() && ageW > 0.0f)
        label(ctx, row.ent(), 4, age, ageW, 16.0f, theme::text_faint(),
              theme::type::CAPTION, dbg + "_age", TextAlignment::Right, false,
              layer);
    return row.ent().get<afterhours::ui::HasClickListener>().down;
}

}  // namespace ecs::board_ui
