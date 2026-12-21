#pragma once

// The tab strip's palette and its two rasterizer constants.
//
// Split out of tab_bar_system.h so a headless unit test can reach it. That
// header includes afterhours' clipboard plugin for the context menu's Copy
// item, and that plugin calls sapp_* without declaring them (gap #95), so it
// only compiles in a translation unit that has already pulled the whole sokol
// stack in -- which nothing under tests/ does or should. The pin's ink is
// arithmetic with a measured right answer, and arithmetic should not be
// checkable only by taking a screenshot.

#include <bitset>

#include <afterhours/src/plugins/ui/rounded_corners.h>

#include "../ui/theme.h"

namespace ecs {

namespace tab_colors {
// The strip derives from the selected pane's own canvas, and the caller puts
// a PaneScope around each run so these read that pane's palette. A light
// conversation inside a dark window therefore gets a light bar and light tabs,
// while the bed under it stays the app theme's.
//
// December replaced the flat strip this file used to describe. The bar is the
// canvas shaded in Generic RGB, the selected tab is the lifted stage colour
// it shares with the mini window, and inactive tabs are translucent
// silhouettes rather than the window colour.
//
// The composited forms are for a strip with no backdrop drawing, which is the
// only case with a single right answer and the case a probe can check to the
// byte. Once a backdrop runs through the strip, the shell lane wants
// tab_inactive_translucent() and no bar fill at all, because flattening the
// alpha loses the effect it exists for.
inline theme::ShellColors shell() { return theme::shell(); }
inline afterhours::Color strip_bg() { return theme::color::to_color(shell().bar); }
inline afterhours::Color tab_active() {
    return theme::color::to_color(theme::roles().tab);
}
// A Multiplex tab continues into its lifted stage, so that one tab wears
// the stage rather than the filed tab. The stage is chrome furniture, so
// it comes from the chrome shell even while a themed pane's scope is up.
inline afterhours::Color tab_stage() { return theme::chrome::stage(); }
inline afterhours::Color tab_inactive() {
    const theme::ShellColors sh = shell();
    return theme::color::to_color(sh.rail);
}
inline afterhours::Color tab_inactive_translucent() {
    return theme::color::to_color(shell().inactive);
}
inline afterhours::Color tab_hover() {
    const theme::ShellColors sh = shell();
    return theme::over_opacity(sh.inactive_hover.rgb, sh.rail,
                               sh.inactive_hover.a);
}
inline afterhours::Color tab_hover_translucent() {
    return theme::color::to_color(shell().inactive_hover);
}
// A 1pt text-8% silhouette around an inactive tab, and a text-14% hairline
// along the selected tab's top only. Neither draws in the current strip --
// inactive tabs are words alone and the selected top hairline is deleted --
// but both tokens stay priced here for the surfaces that still ask.
inline afterhours::Color inactive_border() {
    return theme::over_opacity(theme::roles().tab_ink, tab_inactive(),
                               theme::opacity::kTabBorder);
}
inline afterhours::Color selected_top_hairline() {
    return theme::over_opacity(theme::roles().tab_ink, theme::roles().tab,
                               theme::opacity::kSelectedTabTopHairline);
}
inline afterhours::Color tab_text() { return theme::color::to_color(theme::roles().inactive); }
// The chrome separator token, not a hairline derived from whichever pane
// happens to be selected.
inline afterhours::Color tab_separator() {
    return theme::chrome_tokens().divider;
}

// The pin's ink, before it composites over whichever tab carries it: muted at
// 70%, the same ink whether or not the tab is current. Reading it off the
// tab's title colour is the regression this guards, because on a dark theme
// that makes a white pin on the one tab a reader looks at most.
inline afterhours::Color pin_ink() {
    return theme::color::to_color(theme::roles().close, 1.0);
}
// The close mark's ink, which is not the tab's title colour either. The
// reference gives it its own muted foreground at full opacity, so the mark is
// one colour on every tab; two facts were sharing one constant here, and
// making an inactive title track selection would have taken the mark with it.
inline afterhours::Color close_ink() { return theme::color::to_color(theme::roles().close); }
inline afterhours::Color tab_text_act() { return theme::text_primary(); }
inline afterhours::Color close_hover(afterhours::Color backdrop) {
    return theme::button_hover_on(backdrop);
}
inline afterhours::Color border() { return theme::hairline_on(strip_bg()); }
inline afterhours::Color tab_outline() { return inactive_border(); }
inline afterhours::Color accent() { return theme::accent(); }
// A thread's own stripe role held to the surface its diagonals actually
// stand on, at the reference's 3.4:1 (SessionThemeMark.bar). A filed stripe
// already clears its own tab and rail, so the hold only bites on a foreign
// rail or a custom theme, and a stripe that clears comes back untouched.
inline afterhours::Color stripe_on(theme::Rgb stripe,
                                   afterhours::Color ground) {
    return theme::color::to_color(theme::color::readable_ink(
        stripe, theme::color::from_color(ground), 3.4));
}
// An unselected tab keeps its alpha: the derived silhouette at 78%, rising
// to 90% on hover, so a backdrop can show through it. The selected tab has
// no full stroke, only a top hairline in text at 14%; an inactive one gets
// a text-8% silhouette edge.
inline afterhours::Color tab_silhouette(bool hovered) {
    return hovered ? tab_hover_translucent() : tab_inactive_translucent();
}
inline afterhours::Color tab_hairline(bool selected) {
    return theme::color::to_color(
        theme::roles().tab_ink,
        selected ? theme::opacity::kSelectedTabTopHairline
                 : theme::opacity::kTabBorder);
}
inline constexpr float kTabCorner = theme::radius::kTab;
inline constexpr float kTabFootReach = theme::geometry::tabs::kFootReach;
inline constexpr float kTabBorderPx = theme::stroke::kHairline;
// The chip's own horizontal padding, and the close mark's box, both read out
// of `TabStrip.swift`: `TabChip.body` is `.padding(.horizontal, 10)` and its
// `closeButton` is `.frame(width: 14, height: 14)`. `TabTooltip` restates the
// same two as `horizontalPadding = 10` and `markWidth = 14`, which is the
// source agreeing with itself.
//
// Confirmed on `ref/02_thread.png`, whose one tab is the unpinned state and
// therefore the only frame in the set that draws a close mark at all: the
// chip runs x284..504 and the xmark's ink is x483..490, centred on 486.5,
// against the 487.0 this pair predicts.
inline constexpr float kChipPadPx = 10.0f;
inline constexpr float kCloseBoxPx = 14.0f;
// The mark inside that box. Lucide's `close` sprite inks its whole blit
// square, so the blit IS the mark: at the 11px hanabi used elsewhere it came
// out x482..491 y43..53 against the reference's x483..490 y46..53 -- three
// pixels too wide, three too tall, and centred a pixel and a half high.
// Sized and biased to the reference's own extent.
inline constexpr float kCloseGlyphPx = 8.0f;
inline constexpr float kCloseYBias = 1.0f;
// afterhours rasterizes a w*h box at (x,y) as (w+1)*(h+1) pixels anchored at
// (x-1,y-1), so a tab whose OUTER edge must land on the reference's measured
// 220x34 at (284,32) is asked for as 219x33 at (285,33) (gap #80).
inline constexpr float kRasterGrow = 1.0f;
// The `+` sits half a pixel high against the reference, and it STAYS there.
//
// Measured on `ref/01_home.png`: the reference's plus runs y43..55 with a
// three-row crossbar on y48..50; hanabi's runs y42..55 with a two-row crossbar
// on y48..49. A half-pixel bias reproduces the reference's geometry exactly --
// same span, same three rows -- and it scores WORSE, 75 diff px against 84.
//
// Not a paradox, and worth the paragraph because the shape of it recurs
// everywhere in this strip. hanabi draws this mark at (141,141,153) and the
// reference draws it at (148,148,172): nineteen units apart on blue, where the
// comparison's tolerance is twelve. So every pixel of this glyph is already a
// difference on colour alone, and the two rows the bias ADDS are two more of
// them. Recoloured to the reference's own ink and re-scored, the order flips
// and the bias wins, 54 px against 56. The geometry fix is right and it is
// blocked on the palette, not on itself -- hanabi's greys are neutral and
// the reference's carry a violet cast, which is a whole-palette observation and is
// written up in FRICTION_LOG.md under this branch.
//
// Left at zero anyway, because the geometry claim is weaker than it looks:
// hanabi's plus is Lucide's and the reference's is SF Symbols', and there is no
// obligation on one icon set to sit where the other one does. The ink is a
// real defect; half a pixel between two different glyphs is not.
inline constexpr float kPlusYBias = 0.0f;
// Gap #81, fixed upstream at 62bc429: the enum now names the bits the way the
// backends read them (TOP_LEFT=3, TOP_RIGHT=2, BOTTOM_LEFT=1, BOTTOM_RIGHT=0),
// so the corners named here are the corners rounded on screen. Before that pin
// this helper had to name the bottom two to round the top two; the bits it must
// produce are pinned by test_tab_colors (bits 3 and 2 set, 1 and 0 clear).
// RoundedCorners::top_round() still also rounds BOTTOM_RIGHT, so keep naming
// the two corners explicitly.
inline std::bitset<4> tab_corners_top_round_bottom_square() {
    using afterhours::ui::imm::CornerState;
    return afterhours::ui::imm::RoundedCorners()
        .all_sharp()
        .top_left(CornerState::ROUND)
        .top_right(CornerState::ROUND)
        .get();
}
}  // namespace tab_colors

}  // namespace ecs
