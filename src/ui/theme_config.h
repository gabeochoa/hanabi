#pragma once

// ---------------------------------------------------------------------------
// App-level afterhours theme configuration.
//
// afterhours' ThemeDefaults holds TWO Themes (upstream b6af466 "Scope a theme
// to the frame that set it"):
//
//   app_default -- what the app configured at startup. Persists.
//   theme       -- what is in effect THIS FRAME. The UI systems call
//                  ThemeDefaults::begin_frame() once per frame, which does
//                  `theme = app_default`.
//
// Everything that resolves a colour or a layout metric reads `theme`, so a
// write to `theme` alone is a per-FRAME override: it survives until the first
// begin_frame and then silently vanishes. That is the point of the split -- a
// screen can set its own theme without leaking into the next one -- and it is
// a trap for app configuration, which has to outlive the frame. Hanabi hit it
// on the pin bump: font_sizing set in preload was gone by frame one, so every
// FontSize::Large label fell back to the library's own tier and grew.
//
// afterhours' own setters (set_theme, set_theme_color, set_click_activation_
// mode, set_highlight_mode) already write both slots. The fields hanabi
// configures -- font_sizing, focus ring, roundness, arrows_tab, ui_scale --
// have no such setter, so they call this after writing `theme`.
//
// scripts/check_theme_config.py enforces the pairing.
// ---------------------------------------------------------------------------

#include <afterhours/src/plugins/ui/theme.h>

#include "theme.h"

namespace hanabi::ui {

// Promote the configured frame theme to the app default, so it survives
// ThemeDefaults::begin_frame().
inline void publish_app_theme() {
    auto& defaults = afterhours::ui::imm::ThemeDefaults::get();
    defaults.app_default = defaults.theme;
}


// The library's own theme, from hanabi's tokens.
//
// This used to be eight hard-coded colours in preload, in a blue that appears
// nowhere else in the app, and nothing ever updated them: a focused field's
// edge drew in that blue in both themes, and a reader's accent never reached
// it. Several comments in the tree carefully explain that ctx.theme.accent is
// "a different blue" from theme::accent(), which was true and is the sort of
// fact that shouldn't have to be known.
//
// Furniture wears the app theme, so this reads chrome_tokens() rather than
// whichever pane is up. A pane that needs its own ground under a library
// widget still sets that field itself, as the composer does.
inline void apply_tokens(afterhours::ui::Theme& out) {
    const theme::Tokens& t = theme::chrome_tokens();
    const theme::DeclaredColors& c = t.resolved.declared;
    const auto paint = [](theme::Rgb x) { return theme::color::to_color(x); };
    out.background = t.panel_bg;
    out.surface = t.sidebar_bg;
    out.secondary = paint(c.elevated);
    out.primary = t.button_primary;
    out.accent = t.accent;
    out.error = paint(c.danger);
    out.success = paint(c.success);
    out.warning = paint(c.warning);
    out.focus = t.focus_ring;
    out.selection = t.selection_bg;
    out.font = theme::kDark.text_primary;
    out.darkfont = theme::kLight.text_primary;
    out.font_muted = t.text_secondary;
    out.border = theme::over_opacity(t.resolved.text_secondary, t.panel_bg,
                                     theme::opacity::kFieldBorder);
    out.border_muted = t.border;
    out.surface_raised = t.panel_bg_2;
    out.panel_corner_radius = theme::radius::kCardChrome;
    out.divider_min_hit_thickness =
        theme::geometry::split::kDividerHitThickness;
    out.disabled_opacity =
        static_cast<float>(theme::opacity::kDisabledUnfilledContent);
}

// Put the tokens where both readers will find them: the frame theme the
// renderer resolves through, the app default begin_frame restores from, and
// the context copy the systems build against. Called at the top of every
// frame, because a theme can change mid-session and none of the three would
// otherwise hear about it.
inline void sync_framework_theme(afterhours::ui::Theme& context_theme) {
    apply_tokens(afterhours::ui::imm::ThemeDefaults::get().theme);
    publish_app_theme();
    apply_tokens(context_theme);
}

}  // namespace hanabi::ui
