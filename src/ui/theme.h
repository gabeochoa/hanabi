#pragma once

// Hanabi's theme: eleven declared colours, and everything else derived.
//
// The reference declares eleven colours per theme, which is the single most
// useful fact about its design system and the one hanabi hadn't taken. It used
// to store a flat table of UI-specific hexes per palette, so a colour the
// reference derives — text secondary, a link, the code palette, the bed under
// the cards — was either baked for one theme or simply wrong. The dark code
// background was the clearest case: hanabi matched the declared base to the
// byte, and no theme draws that base.
//
// So the shape here is the reference's. `ThemeDefinition` carries the eleven
// colours and the few catalogued exceptions, `resolve()` runs the rules in
// color_math.h over them, and `Tokens` is the resolved palette plus the named
// fields call sites already read. Those fields are an adapter, not a second
// source of truth: adding a theme means adding eleven colours, never another
// table. Geometry lives in design_tokens.h for the same reason.
//
// Pane and chrome stay apart. `PaneScope` swaps the active palette for one
// pane's own colours, while `chrome_tokens()` keeps furniture on the app
// theme, which is what lets two themed conversations sit side by side without
// repainting the sidebar. A tab strip is the interesting middle case — it
// derives from the selected pane's canvas, so a light conversation inside a
// dark window gets a light bar over a dark bed — and `shell_for()` takes the
// canvas for exactly that reason.

#include "../util/atlas_guard.h"
#include "../util/prof.h"
#include "../util/reading_prefs.h"
#include "../util/text_cache.h"
#include "appearance_sink.h"
#include "color_math.h"
#include "design_tokens.h"
#include "font_system.h"
#include "../core/theme_presets.h"
#include <afterhours/src/drawing_helpers.h>

#include <array>
#include <bitset>
#include <cmath>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace theme {

using Color = afterhours::Color;
using color::Rgb;

enum class Mode { Dark, Light };

// The eleven colours a theme declares. The aliases matter when reading drawing
// code: header and sidebar are the surface, your bubble is the accent surface,
// the agent bubble is elevated, and attention is warning. Muted here is the
// DECLARED muted, which isn't text secondary in the light default.
struct DeclaredColors {
    Rgb background;      // canvas
    Rgb surface;         // header, sidebar
    Rgb accent_surface;  // your bubble
    Rgb elevated;        // the agent bubble
    Rgb accent;
    Rgb highlight;  // violet in both defaults; orange stays on warning
    Rgb success;
    Rgb warning;  // attention
    Rgb danger;
    Rgb text_primary;
    Rgb muted;
};

// The filed roles an ordinary surface paints from. The eleven slots above
// are still what a reader edits and what syntax and status derive from,
// but they aren't the palette any more: canvas, rail, tab, header, bubbles,
// dock, field and every ink come from this table, one sRGB value per role.
// A light pane's selected tab read white-on-white in a dark window, and
// this is the fix. Custom themes derive the same roles instead of filing
// them (roles_for below).
struct ThemeRoles {
    Rgb canvas, rail, tab, tab_ink, close, inactive, stripe;
    Rgb header, header_ink, header_icon;
    Rgb bot, user, bot_ink, user_ink, stamp;
    Rgb dock, field, input, placeholder, toolbar, tool_icon;
    Rgb send, send_ink, border, cap_ink, cap_fill;
};

struct ThemeDefinition {
    const char* name = "";
    DeclaredColors colors;
    std::optional<ThemeRoles> roles;
    // Catalogued fills, where a theme names its own rather than taking the
    // deepening. A theme with an on-accent override keeps its fills raw.
    std::optional<Rgb> accent_fill;
    std::optional<Rgb> danger_fill;
    std::optional<Rgb> on_accent;
};

enum class Tone { Accent, Highlight, Success, Warning, Danger };

struct ToneColors {
    Rgb tinted_ink;  // corrected for a 16% tint on the surface
    Rgb filled;      // deepened until white clears 4.5:1
};

// Ground opacities over a backdrop, from the legibility maths rather than a
// table. With no backdrop every one of these is 1, and while the window is
// translucent chrome over the ground stays solid instead of stacking
// translucency on translucency.
struct GroundOpacities {
    double user_bubble = 1.0;
    double agent_bubble = 1.0;
    double sidebar = 1.0;
    double settings = 1.0;
    double composer_strip = 1.0;
    double composer_dock = 1.0;
    double window_floor_canvas = 1.0;
    double window_floor_surface = 1.0;
};

// One palette, resolved. Colours stay unrounded (see color_math.h), so a
// composite of a derived ink doesn't inherit a rounding it never had.
struct ResolvedColors {
    DeclaredColors declared;
    ThemeRoles roles;
    bool dark = true;
    Rgb text_secondary;
    double tertiary_alpha = opacity::kTertiaryStart;
    Rgb link;
    Rgb accent_fill;
    Rgb danger_fill;
    Rgb highlight_fill;
    Rgb switch_off_track;
    Rgb switch_off_knob;
    Rgb chip_on_ink;
    Rgb on_accent;
    std::array<ToneColors, 5> tones{};
    color::SyntaxColors syntax;
    GroundOpacities grounds;
};

// The shell's colours. Bed is the one shaded colour left: the rail is
// solid over the backdrop, the selected tab is the filed tab, inactive
// tabs are clear words on that rail, and only a Multiplex stage still
// lifts the canvas. A tab strip is pane-local, so shell_for takes the
// selected pane's roles; the bed takes the app theme's.
struct ShellColors {
    Rgb bed;
    Rgb rail;
    Rgb bar;             // the rail, under its old name
    Rgb stage;           // a Multiplex stage and its outer tab
    Rgb mini_selected;   // the filed tab, mini and outer alike
    color::Rgba inactive;
    color::Rgba inactive_hover;
    color::Rgba veil;  // bed over a backdrop
};

inline ShellColors shell_for(const ThemeRoles& roles) {
    ShellColors out;
    out.bed = color::shaded(roles.canvas, 0.45, 0.14);
    out.rail = roles.rail;
    out.bar = roles.rail;
    out.stage = color::lifted(roles.canvas, 0.17, 0.07);
    out.mini_selected = roles.tab;
    out.inactive = {roles.rail, 0.0};
    out.inactive_hover = {color::lifted(roles.canvas, 0.07, 0.09),
                          opacity::kInactiveTabHover};
    out.veil = {out.bed, opacity::kBackdropVeilBed};
    return out;
}
inline ShellColors shell_for(Rgb canvas) {
    ThemeRoles bare{};
    bare.canvas = canvas;
    bare.rail = color::shaded(canvas, 0.28, 0.07);
    bare.tab = color::lifted(canvas, 0.17, 0.07);
    return shell_for(bare);
}

inline Rgb tone_declared(const DeclaredColors& c, Tone tone) {
    switch (tone) {
        case Tone::Accent: return c.accent;
        case Tone::Highlight: return c.highlight;
        case Tone::Success: return c.success;
        case Tone::Warning: return c.warning;
        case Tone::Danger: return c.danger;
    }
    return c.accent;
}

namespace detail {

// The declared syntax bases, which no theme draws. They're here because the
// derivation needs their hues; the background in each is carried only so the
// struct is whole, and nothing reads it.
inline color::SyntaxColors syntax_base(bool dark) {
    const auto rgb = [](int r, int g, int b) {
        return color::from_color(Color{static_cast<unsigned char>(r),
                                       static_cast<unsigned char>(g),
                                       static_cast<unsigned char>(b), 255});
    };
    if (dark)
        return {rgb(0x04, 0x07, 0x0C), rgb(0xE6, 0xED, 0xF3),
                rgb(0xC7, 0x92, 0xEA), rgb(0x7F, 0xD9, 0x8C),
                rgb(0x8B, 0x9B, 0xA5), rgb(0xF5, 0x93, 0x56),
                rgb(0x5C, 0xC6, 0xF0), rgb(0xEB, 0xD8, 0x6B),
                rgb(0xF0, 0x9A, 0xA8)};
    return {rgb(0xD8, 0xDF, 0xE8), rgb(0x12, 0x14, 0x17),
            rgb(0x7A, 0x21, 0xA8), rgb(0x1A, 0x63, 0x38),
            rgb(0x4A, 0x58, 0x60), rgb(0x9E, 0x36, 0x00),
            rgb(0x0B, 0x5C, 0x8A), rgb(0x63, 0x50, 0x00),
            rgb(0x98, 0x21, 0x4F)};
}

// The accent hues rotate against: the dark default's for dark themes, the
// light default's for light ones.
inline Rgb syntax_reference_accent(bool dark);

}  // namespace detail

// A theme with no filed row derives its roles: canvas, tab and bubbles
// stay authored, the rail and dock and field mix from them, and every ink
// is then held to the ground it actually draws on.
inline ThemeRoles roles_for(const ThemeDefinition& definition) {
    if (definition.roles.has_value()) return *definition.roles;
    const DeclaredColors& c = definition.colors;
    const bool dark = color::is_dark(c.background);
    const auto hex = [](int r, int g, int b) {
        return Rgb{r / 255.0, g / 255.0, b / 255.0};
    };
    ThemeRoles out{};
    out.canvas = c.background;
    out.tab = c.surface;
    out.header = c.surface;
    out.bot = c.elevated;
    out.user = c.accent_surface;
    out.rail = dark ? color::tinted(hex(0x10, 0x11, 0x17), c.background, 0.13)
                    : color::tinted(hex(0xAB, 0xAD, 0xB4), c.background, 0.24);
    out.dock = color::tinted(c.background, c.surface, 0.32);
    out.field = dark ? color::tinted(c.surface, c.background, 0.15)
                     : color::tinted(color::kWhite, c.background, 0.56);
    out.tab_ink = color::readable_ink(c.text_primary, out.tab);
    out.header_ink = color::readable_ink(c.text_primary, out.header);
    out.bot_ink = color::readable_ink(c.text_primary, out.bot);
    out.user_ink = color::readable_ink(c.text_primary, out.user);
    out.input = color::readable_ink(c.text_primary, out.field);
    out.stamp = c.muted;
    out.close = color::readable_ink(c.muted, out.tab);
    out.inactive = color::readable_ink(c.muted, out.rail);
    out.header_icon = out.close;
    out.placeholder = color::readable_ink(c.muted, out.field);
    out.toolbar = color::readable_ink(c.muted, out.dock);
    out.tool_icon = out.toolbar;
    out.stripe = color::readable_ink(
        color::readable_ink(c.accent, out.tab, 3.4), out.rail, 3.4);
    out.send = color::readable_ink(c.highlight, out.dock, 3.25);
    out.send_ink = color::contrast(color::kBlack, out.send) >=
                           color::contrast(color::kWhite, out.send)
                       ? color::kBlack
                       : color::kWhite;
    out.border = color::readable_ink(
        color::tinted(c.muted, out.tab, 0.60), out.field, 3.05);
    out.cap_ink = out.tab_ink;
    out.cap_fill = out.tab;
    return out;
}

inline ResolvedColors resolve(const ThemeDefinition& definition) {
    const DeclaredColors& c = definition.colors;
    ResolvedColors out;
    out.declared = c;
    out.roles = roles_for(definition);
    const ThemeRoles& ro = out.roles;
    out.dark = color::is_dark(c.background);
    out.text_secondary =
        color::secondary_ink(ro.stamp, ro.canvas, ro.tab, ro.stripe);
    out.tertiary_alpha = color::tertiary_alpha(ro.stamp, ro.canvas, ro.tab);
    out.link = color::link_ink(ro.stripe, ro.tab_ink, ro.canvas);
    // Accent and danger deepen until white clears 5:1. Highlight stops at
    // 4.5:1, which is why the send disc is brighter than a primary button.
    if (definition.on_accent.has_value()) {
        out.accent_fill = definition.accent_fill.value_or(c.accent);
        out.danger_fill = definition.danger_fill.value_or(c.danger);
    } else {
        out.accent_fill =
            definition.accent_fill.value_or(color::deepened(ro.stripe, 5.0));
        out.danger_fill =
            definition.danger_fill.value_or(color::deepened(c.danger, 4.5));
    }
    out.highlight_fill = color::deepened(c.highlight, 4.5);
    out.on_accent = definition.on_accent.value_or(color::kWhite);
    out.switch_off_track = color::switch_off_track(ro.stamp, ro.canvas, ro.tab);
    out.switch_off_knob =
        color::luminance(out.switch_off_track) > color::kDirectionFlipLuminance
            ? color::kBlack
            : color::kWhite;
    {
        const std::array<Rgb, 2> surfaces{ro.canvas, ro.tab};
        out.chip_on_ink =
            color::ink_on_tint(ro.stripe, surfaces, opacity::kChipFill);
    }
    for (std::size_t i = 0; i < out.tones.size(); ++i) {
        const Rgb tone = tone_declared(c, static_cast<Tone>(i));
        const std::array<Rgb, 1> surface{ro.tab};
        out.tones[i] = {
            color::ink_on_tint(tone, surface, opacity::kTintedPillOn),
            color::deepened(tone, 4.5)};
    }
    out.syntax = color::derive_syntax(
        c.background, c.elevated, c.accent,
        detail::syntax_reference_accent(out.dark),
        detail::syntax_base(out.dark), out.dark);

    GroundOpacities& g = out.grounds;
    // Bubbles and the composer are opaque over the shader now. The sidebar
    // and Settings still price themselves with the old bands, which is why
    // the maths stays.
    g.user_bubble = 1.0;
    g.agent_bubble = 1.0;
    g.composer_strip = 1.0;
    g.composer_dock = 1.0;
    // Both bubbles price hypothetically -- max(0.60, the AA floor over
    // the shader's behinds) each -- and the larger one sets the band,
    // even though the bubbles themselves draw opaque. Hardcoding 0.60
    // priced every theme like the defaults.
    const double bubble = std::max(
        color::bubble_opacity(ro.tab_ink, ro.user, ro.canvas),
        color::bubble_opacity(ro.tab_ink, ro.bot, ro.canvas));
    const double own_surface = color::bubble_opacity(ro.tab_ink, ro.tab, ro.canvas);
    const double own_canvas = color::bubble_opacity(ro.tab_ink, ro.canvas, ro.canvas);
    g.sidebar = color::strip_opacity(bubble, own_surface,
                                     transparency::kSidebarSettingsBand[0],
                                     transparency::kSidebarSettingsBand[1]);
    g.settings = color::strip_opacity(bubble, own_canvas,
                                      transparency::kSidebarSettingsBand[0],
                                      transparency::kSidebarSettingsBand[1]);
    const std::array<Rgb, 2> desktops{color::kWhite, color::kBlack};
    g.window_floor_canvas = color::fill_floor(ro.tab_ink, ro.canvas, desktops);
    g.window_floor_surface = color::fill_floor(ro.tab_ink, ro.tab, desktops);
    return out;
}

// The complete token set call sites read: the resolved palette, plus named
// 8-bit fields built from it in tokens_from(). A field that's a composite
// names its ground in that function, because a translucent token has no
// single hex and storing one answer for every surface is how the old table
// went wrong. Where a call site knows its own ground it should composite
// there instead (hairline_on(), row_hover_on() and friends).
struct Tokens {
    const char* name = "";
    ResolvedColors resolved;

    // Window chrome
    Color window_bg;
    Color sidebar_bg;
    Color panel_bg;    // transcript / main
    Color panel_bg_2;  // search field ground, and hanabi's raised cards
    Color border;
    Color border_soft;
    Color section_header_bg;
    Color divider;

    // Text
    Color text_primary;
    Color text_secondary;
    Color text_faint;  // tertiary, still translucent
    Color empty_state_text;

    // Accent / interactive
    Color accent;
    Color accent_soft;
    Color find_match;
    Color selection_bg;
    Color link;
    Color button_primary;
    Color button_secondary;
    Color hover_bg;  // a ROW wash; buttons wash harder on a dark pane
    Color selected_bg;
    Color row_separator;
    Color focus_ring;

    Color disabled_bg;
    Color disabled_text;
    Color destructive;
    Color dot;

    // Tag chips: a tinted pill, the tone at 16% under its corrected ink
    Color tag_blocked_fg, tag_blocked_bg;
    Color tag_ready_fg, tag_ready_bg;
    Color tag_done_fg, tag_done_bg;

    // On-background status hues, distinct from the on-pill inks above: a
    // header or glyph needs a hue that carries its meaning on the plane.
    Color status_blocked, status_review;

    Color role_user, role_assistant, role_system, role_tool;
    Color bubble_user_bg, bubble_assistant_bg, bubble_other_bg;
    Color status_active, status_idle, status_archived;

    // Fenced code, all of it derived
    Color syntax_plain, syntax_keyword, syntax_type, syntax_string,
        syntax_comment, syntax_number, syntax_function, syntax_property,
        syntax_punct;
    Color code_bg;
};

inline Tokens tokens_from(const ThemeDefinition& definition) {
    Tokens t;
    t.name = definition.name;
    t.resolved = resolve(definition);
    const ResolvedColors& r = t.resolved;
    const DeclaredColors& c = r.declared;
    const ThemeRoles& ro = r.roles;
    const auto paint = [](Rgb x, double a = 1.0) { return color::to_color(x, a); };
    const auto on = [](Rgb x, Rgb ground, double o) {
        return color::to_color(color::tinted(x, ground, o));
    };

    t.window_bg = paint(ro.canvas);
    t.sidebar_bg = paint(ro.tab);
    t.panel_bg = paint(ro.canvas);
    // Text at 6% over the surface: the search field's ground. Hanabi's raised
    // cards borrow it too, which is a surface decision rather than a token
    // one, and it's left where it was.
    t.panel_bg_2 = on(ro.tab_ink, ro.tab, opacity::kSearchFieldGround);
    t.border = on(r.text_secondary, ro.canvas, opacity::kSeparator);
    t.border_soft = paint(r.text_secondary, opacity::kSeparator);
    t.section_header_bg = paint(ro.tab);
    t.divider = t.border;

    t.text_primary = paint(ro.tab_ink);
    t.text_secondary = paint(r.text_secondary);
    t.text_faint = paint(ro.stamp, r.tertiary_alpha);
    t.empty_state_text = paint(r.text_secondary);

    t.accent = paint(ro.stripe);
    t.accent_soft = paint(ro.stripe, opacity::kStatusTint);
    // The find band takes the highlight hue. Its alpha is hanabi's own choice
    // -- the reference doesn't state one for this surface -- and it's the
    // alpha that shipped, so only the hue moves.
    t.find_match = paint(c.highlight, r.dark ? 90.0 / 255.0 : 120.0 / 255.0);
    t.selection_bg = paint(ro.stripe, r.dark ? 96.0 / 255.0 : 70.0 / 255.0);
    t.link = paint(r.link);
    t.button_primary = paint(r.accent_fill);
    t.button_secondary = paint(ro.bot);
    t.hover_bg = paint(ro.tab_ink, opacity::kRowHover);
    t.selected_bg = on(ro.stripe, ro.tab, opacity::kSelected);
    t.row_separator = t.border;
    t.focus_ring = paint(ro.stripe);

    t.disabled_bg = paint(ro.bot);
    t.disabled_text = paint(ro.tab_ink, opacity::kDisabledUnfilledContent);
    t.destructive = paint(c.danger);
    t.dot = paint(ro.stripe);

    const auto pill = [&](Tone tone, Color& fg, Color& bg) {
        fg = paint(r.tones[static_cast<std::size_t>(tone)].tinted_ink);
        bg = paint(tone_declared(c, tone), opacity::kTintedPillOn);
    };
    pill(Tone::Danger, t.tag_blocked_fg, t.tag_blocked_bg);
    pill(Tone::Success, t.tag_ready_fg, t.tag_ready_bg);
    // Done is a settled state: the muted ink, not a hue.
    t.tag_done_fg = paint(r.text_secondary);
    t.tag_done_bg = paint(r.text_secondary, opacity::kTintedPillOn);

    t.status_blocked = paint(c.danger);
    t.status_review = paint(c.success);
    t.role_user = paint(ro.stripe);
    t.role_assistant = paint(c.success);
    t.role_system = paint(c.highlight);
    t.role_tool = paint(r.text_secondary);
    t.bubble_user_bg = paint(ro.user);
    t.bubble_assistant_bg = paint(ro.bot);
    t.bubble_other_bg = paint(ro.tab);
    t.status_active = paint(c.success);
    t.status_idle = paint(c.warning);
    t.status_archived = paint(r.text_secondary);

    t.syntax_plain = paint(r.syntax.plain);
    t.syntax_keyword = paint(r.syntax.keyword);
    t.syntax_type = paint(r.syntax.type);
    t.syntax_string = paint(r.syntax.string);
    t.syntax_comment = paint(r.syntax.comment);
    t.syntax_number = paint(r.syntax.number);
    t.syntax_function = paint(r.syntax.function);
    t.syntax_property = paint(r.syntax.property);
    t.syntax_punct = paint(r.syntax.plain);
    t.code_bg = paint(r.syntax.background);
    return t;
}

namespace detail {
inline Rgb hex32(std::uint32_t v) {
    return Rgb{((v >> 16) & 255) / 255.0, ((v >> 8) & 255) / 255.0,
               (v & 255) / 255.0};
}
inline std::optional<Rgb> optional_hex(std::uint32_t v) {
    return v == 0 ? std::nullopt : std::optional<Rgb>(hex32(v));
}
inline ThemeDefinition definition_of(const hanabi::theme_presets::Preset& p) {
    const auto slot = [&](std::size_t i) {
        return Rgb{p.slots[i][0], p.slots[i][1], p.slots[i][2]};
    };
    const auto role = [&](std::size_t i) { return hex32(p.roles[i]); };
    return ThemeDefinition{
        p.key,
        {slot(0), slot(1), slot(2), slot(3), slot(4), slot(5), slot(6),
         slot(7), slot(8), slot(9), slot(10)},
        ThemeRoles{role(0), role(1), role(2), role(3), role(4), role(5),
                   role(6), role(7), role(8), role(9), role(10), role(11),
                   role(12), role(13), role(14), role(15), role(16), role(17),
                   role(18), role(19), role(20), role(21), role(22), role(23),
                   role(24), role(25)},
        optional_hex(p.accent_fill), optional_hex(p.danger_fill),
        optional_hex(p.on_accent)};
}
inline const std::vector<ThemeDefinition>& definitions() {
    static const std::vector<ThemeDefinition> all = [] {
        std::vector<ThemeDefinition> out;
        for (const auto& p : hanabi::theme_presets::kPresets)
            out.push_back(definition_of(p));
        return out;
    }();
    return all;
}
}  // namespace detail

inline const ThemeDefinition& definition_for(std::string_view preset) {
    for (const ThemeDefinition& d : detail::definitions())
        if (preset == d.name) return d;
    return detail::definitions().front();
}
inline bool preset_is_dark(std::string_view preset) {
    return color::is_dark(definition_for(preset).colors.background);
}
inline const Tokens& tokens_for(std::string_view preset) {
    // Resolving runs binary searches, and a pane can ask every frame.
    // The preset name inside each entry is the whole key, so nothing
    // here can go stale.
    static std::vector<Tokens> cache;
    const ThemeDefinition& d = definition_for(preset);
    for (const Tokens& t : cache)
        if (t.name == d.name) return t;
    cache.push_back(tokens_from(d));
    return cache.back();
}

namespace detail {
// Asked for by name rather than through a pair of inline references, and
// that distinction is load-bearing. The token sets below are inline
// variables, so the linker keeps one initializer for each and nothing
// promises which of them runs first -- within a single translation unit the
// order is the order they're written, and across units it isn't an order at
// all. When the systems lived in main.cpp the written order happened to win.
// Split up, it didn't: kDark's initializer reached a reference that hadn't
// been bound yet and the app segfaulted before main, on --version.
// definition_for() keeps its table in a function-local static, which is
// built on first use whoever asks first, so there's no order left to lose.
inline Rgb syntax_reference_accent(bool dark) {
    return definition_for(dark ? "dark" : "light").colors.accent;
}
}  // namespace detail
inline const Tokens kDark = tokens_for("dark");
inline const Tokens kLight = tokens_for("light");
inline const Tokens kClassic = tokens_for("classic");
inline const Tokens kWin95 = tokens_for("win95");

struct Look {
    Mode mode = Mode::Dark;
    std::string preset = "dark";
    bool operator==(const Look&) const = default;
};
inline Look look_for_preset(std::string_view preset) {
    const ThemeDefinition& d = definition_for(preset);
    return {preset_is_dark(d.name) ? Mode::Dark : Mode::Light, d.name};
}
inline Look look_for_choice(std::string_view choice, bool osDark) {
    if (choice == "system") return look_for_preset(osDark ? "dark" : "light");
    return look_for_preset(choice);
}
inline std::string choice_for_look(const Look& l) { return l.preset; }
inline bool choice_is_light(std::string_view choice, bool osDark) {
    return look_for_choice(choice, osDark).mode == Mode::Light;
}

// The active palette, and the app's own beside it. A pane scope swaps the
// first and leaves the second alone, so furniture drawn while a themed pane is
// up can still ask for the app theme by name.
inline Mode g_mode = Mode::Dark;
inline std::string g_preset = "dark";
inline std::string g_last_dark = "dark";
inline std::string g_last_light = "light";
// Resolved by name for the same reason syntax_reference_accent is: copying
// kDark here would copy whatever that variable held at the moment the linker
// chose to run this initializer, which may be nothing at all.
inline Tokens t = tokens_for("dark");
inline Tokens g_chrome = tokens_for("dark");
inline bool g_in_pane = false;
// The palette a draw closure was built under, restored while it runs.
// DrawScope below says why; the type lives here because a pane scope owns
// the one shared capture its closures use.
struct DrawPalette {
    Mode mode;
    std::string preset, accent;
    Tokens tokens;
};
inline bool g_pane_palette_differs = false;
inline std::shared_ptr<const DrawPalette> g_pane_draw_palette;


inline const Tokens& chrome_tokens() { return g_chrome; }
inline const Tokens& active_tokens() { return t; }

// ---------------------------------------------------------------------------
// Custom colours — the user's edits to a small set of NAMED tokens, layered
// over whichever palette is active.
//
// A token is edited by picking a named swatch, not by typing a hex value, and
// every swatch carries TWO colours: one for dark, one for light. That is the
// whole reason this is not a hex field. The shipped accent is already two
// different blues — {90,128,255} on dark, the deeper {46,90,236} on light —
// because one colour that reads well on a near-black pane is washed out on
// white. Letting a single RGB win on both palettes is exactly how the light
// theme shipped muddy the first time.
//
// Only tokens that DECORATE are editable: the accent family and the find
// highlight. Surfaces and text are not on offer, so no choice here can leave a
// pane without contrast.
//
// The edits live in this pair of choice keys rather than in a copy of the
// Tokens struct, so a swatch added or corrected in a later build reaches
// people who already made a choice, instead of freezing whatever hex their
// settings file happened to capture.
// ---------------------------------------------------------------------------
struct Swatch {
    const char* key;
    const char* label;
    Color dark;
    Color light;
};

// Accent: buttons, the focus ring, links, the attention dot.
inline constexpr Swatch kAccentSwatches[] = {
    {"violet", "Violet", {166, 128, 255, 255}, {104, 58, 214, 255}},
    {"green", "Green", {96, 200, 140, 255}, {22, 118, 72, 255}},
    {"amber", "Amber", {235, 170, 66, 255}, {166, 102, 8, 255}},
};

// Find highlight: the band behind a find-in-conversation match. The
// theme's violet by default, and every alternative stays a BAND — the palette's own alpha is
// kept, only the hue is replaced, so a match can never turn into a solid block
// that hides the text under it.
inline constexpr Swatch kHighlightSwatches[] = {
    {"green", "Green", {120, 210, 140, 255}, {96, 200, 130, 255}},
    {"pink", "Pink", {240, 130, 190, 255}, {240, 140, 190, 255}},
    {"blue", "Blue", {110, 170, 255, 255}, {120, 175, 255, 255}},
};

// "default" is the absence of an edit rather than a swatch of its own: the
// palette's own colour is left alone, so correcting a palette reaches everyone
// who never chose anything.
inline constexpr const char* kDefaultChoice = "default";

inline std::string g_accent_choice = kDefaultChoice;
inline std::string g_highlight_choice = kDefaultChoice;
// The reader's contrast, in percent. 100 is the theme as filed.
inline int g_contrast_percent = 100;
inline int clamp_contrast(int percent) {
    return hanabi::theme_contrast::clamp(percent);
}

// One colour under the current dial, for the few surfaces that paint from
// a filed preset directly -- the theme chips in Settings wear the ground
// they would paint, so they owe the reader the same contrast the pane
// would get.
inline Color contrasted_color(Color c) {
    if (g_contrast_percent == 100) return c;
    const Color out = color::to_color(
        color::contrasted(color::from_color(c), g_contrast_percent / 100.0));
    return Color{out.r, out.g, out.b, c.a};
}

// The dial over a whole resolved palette, after resolution rather than
// before it. Running it over the definition sounds cleaner and isn't:
// the derivations hold secondary ink, syntax and switch tracks to their
// own contrast bars, so a reader who turned the theme down would watch
// prose wash out while code and captions quietly climbed back to the
// bars -- the one order nobody asked for. Over the resolved tokens the
// number means the same thing everywhere, and 100% never reaches here.
// Alpha doesn't move: a 6% wash is still a 6% wash, of a harder colour.
inline void apply_contrast(Tokens& tokens, int percent) {
    if (percent == 100) return;
    const double factor = percent / 100.0;
    ResolvedColors& r = tokens.resolved;
    Rgb* rgbs[] = {
        &r.declared.background, &r.declared.surface,
        &r.declared.accent_surface, &r.declared.elevated, &r.declared.accent,
        &r.declared.highlight, &r.declared.success, &r.declared.warning,
        &r.declared.danger, &r.declared.text_primary, &r.declared.muted,
        &r.roles.canvas, &r.roles.rail, &r.roles.tab, &r.roles.tab_ink,
        &r.roles.close, &r.roles.inactive, &r.roles.stripe, &r.roles.header,
        &r.roles.header_ink, &r.roles.header_icon, &r.roles.bot,
        &r.roles.user, &r.roles.bot_ink, &r.roles.user_ink, &r.roles.stamp,
        &r.roles.dock, &r.roles.field, &r.roles.input,
        &r.roles.placeholder, &r.roles.toolbar, &r.roles.tool_icon,
        &r.roles.send, &r.roles.send_ink, &r.roles.border,
        &r.roles.cap_ink, &r.roles.cap_fill, &r.text_secondary, &r.link,
        &r.accent_fill, &r.danger_fill, &r.highlight_fill,
        &r.switch_off_track, &r.switch_off_knob, &r.chip_on_ink,
        &r.on_accent, &r.syntax.background, &r.syntax.plain,
        &r.syntax.keyword, &r.syntax.string, &r.syntax.comment,
        &r.syntax.number, &r.syntax.type, &r.syntax.function,
        &r.syntax.property,
    };
    for (Rgb* c : rgbs) *c = color::contrasted(*c, factor);
    for (ToneColors& tone : r.tones) {
        tone.tinted_ink = color::contrasted(tone.tinted_ink, factor);
        tone.filled = color::contrasted(tone.filled, factor);
    }
    Color* colors[] = {
        &tokens.window_bg, &tokens.sidebar_bg, &tokens.panel_bg,
        &tokens.panel_bg_2, &tokens.border, &tokens.border_soft,
        &tokens.section_header_bg, &tokens.divider, &tokens.text_primary,
        &tokens.text_secondary, &tokens.text_faint,
        &tokens.empty_state_text, &tokens.accent, &tokens.accent_soft,
        &tokens.find_match, &tokens.selection_bg, &tokens.link,
        &tokens.button_primary, &tokens.button_secondary, &tokens.hover_bg,
        &tokens.selected_bg, &tokens.row_separator, &tokens.focus_ring,
        &tokens.disabled_bg, &tokens.disabled_text, &tokens.destructive,
        &tokens.dot, &tokens.tag_blocked_fg, &tokens.tag_blocked_bg,
        &tokens.tag_ready_fg, &tokens.tag_ready_bg, &tokens.tag_done_fg,
        &tokens.tag_done_bg, &tokens.status_blocked, &tokens.status_review,
        &tokens.role_user, &tokens.role_assistant, &tokens.role_system,
        &tokens.role_tool, &tokens.bubble_user_bg,
        &tokens.bubble_assistant_bg, &tokens.bubble_other_bg,
        &tokens.status_active, &tokens.status_idle,
        &tokens.status_archived, &tokens.syntax_plain,
        &tokens.syntax_keyword, &tokens.syntax_type, &tokens.syntax_string,
        &tokens.syntax_comment, &tokens.syntax_number,
        &tokens.syntax_function, &tokens.syntax_property,
        &tokens.syntax_punct, &tokens.code_bg,
    };
    for (Color* c : colors) {
        const Color out =
            color::to_color(color::contrasted(color::from_color(*c), factor));
        *c = Color{out.r, out.g, out.b, c->a};
    }
}

inline const Swatch* find_swatch(const Swatch* list, size_t n,
                                 const std::string& key) {
    for (size_t i = 0; i < n; ++i)
        if (key == list[i].key) return &list[i];
    // Unknown (a hand-edited settings file, or a swatch dropped in a later
    // build) reads as no edit at all rather than as a crash or a black UI.
    return nullptr;
}

inline const Swatch* accent_swatch() {
    return find_swatch(kAccentSwatches, std::size(kAccentSwatches),
                       g_accent_choice);
}
inline const Swatch* highlight_swatch() {
    return find_swatch(kHighlightSwatches, std::size(kHighlightSwatches),
                       g_highlight_choice);
}

// Replace a token's HUE and keep its own alpha: find_match is a band, and its
// alpha is what makes it one rather than a slab.
inline void set_hue(Color& dst, Color hue) {
    dst = Color{hue.r, hue.g, hue.b, dst.a};
}

// Re-layer the custom colours over the freshly-loaded palette. Called by
// set_mode, so a theme switch never drops someone's accent.
//
// A chosen accent replaces one of the eleven and the palette resolves again,
// rather than a handful of fields taking the new hue while the selected row,
// the link and the code palette keep the old one. That's the whole point of
// deriving: there's nothing left behind to forget. The catalogued accent fill
// goes with it, since it catalogues a fill for an accent this theme no longer
// has.
//
// Resolving runs a few binary searches, and a pane scope can ask for it every
// frame, so the answers are kept. The key is the whole input — palette, both
// choice keys and the contrast -- so an entry can't go stale, and a hit
// allocates nothing.
inline void apply_custom() {
    g_pane_draw_palette.reset();  // the tokens are about to move
    const Swatch* accent = accent_swatch();
    if (accent == nullptr && g_contrast_percent == 100) {
        t = tokens_for(g_preset);
        if (const Swatch* h = highlight_swatch())
            set_hue(t.find_match, g_mode == Mode::Light ? h->light : h->dark);
        if (!g_in_pane) g_chrome = t;
        return;
    }
    struct Entry {
        std::string preset;
        std::string accent;
        std::string find;
        int contrast = 100;
        Tokens tokens;
    };
    static std::vector<Entry> cache;
    for (const Entry& e : cache) {
        if (e.preset == g_preset && e.accent == g_accent_choice &&
            e.find == g_highlight_choice &&
            e.contrast == g_contrast_percent) {
            t = e.tokens;
            if (!g_in_pane) g_chrome = t;
            return;
        }
    }
    if (accent == nullptr) {
        t = tokens_for(g_preset);
    } else {
        const Rgb chosen = color::from_color(
            g_mode == Mode::Light ? accent->light : accent->dark);
        ThemeDefinition definition = definition_for(g_preset);
        definition.colors.accent = chosen;
        definition.accent_fill.reset();
        definition.on_accent.reset();
        definition.roles.reset();  // a custom accent derives its roles
        t = tokens_from(definition);
    }
    if (const Swatch* h = highlight_swatch())
        set_hue(t.find_match, g_mode == Mode::Light ? h->light : h->dark);
    apply_contrast(t, g_contrast_percent);
    // The reference clears its memo outright at 32 entries rather than
    // evicting one at a time. There are only a few dozen combinations
    // here, so this is a bound and not a policy anyone will feel.
    if (cache.size() >= 32) cache.clear();
    cache.push_back(Entry{g_preset, g_accent_choice, g_highlight_choice,
                          g_contrast_percent, t});
    if (!g_in_pane) g_chrome = t;
}

inline void set_look(const Look& wanted) {
    const Look settled = look_for_preset(wanted.preset);
    g_mode = settled.mode;
    g_preset = settled.preset;
    (g_mode == Mode::Dark ? g_last_dark : g_last_light) = g_preset;
    t = tokens_for(g_preset);
    apply_custom();
    hanabi::appearance::publish(g_mode == Mode::Light ? hanabi::appearance::Scheme::Light
                                                       : hanabi::appearance::Scheme::Dark);
}
inline void set_look(std::string_view preset) { set_look(look_for_preset(preset)); }
// Flipping the mode returns to the last preset worn on that side, so
// rotation from Dracula goes to Day and back to Dracula rather than
// quietly resetting somebody to the defaults.
inline void set_mode(Mode m) {
    set_look(m == Mode::Dark ? g_last_dark : g_last_light);
}
inline const std::string& preset() { return g_preset; }
inline Look look() { return {g_mode, g_preset}; }

inline void set_accent_choice(const std::string& key) {
    g_accent_choice = key;
    apply_custom();
}
inline void set_highlight_choice(const std::string& key) {
    g_highlight_choice = key;
    apply_custom();
}
inline void set_contrast_percent(int percent) {
    g_contrast_percent = clamp_contrast(percent);
    apply_custom();
}
inline int contrast_percent() { return g_contrast_percent; }
inline const std::string& accent_choice() { return g_accent_choice; }

class PaneScope {
   public:
    PaneScope(Mode m, const std::string& accent,
              const std::string& palette = "")
        : savedMode_(g_mode), savedPalette_(g_preset),
          savedAccent_(g_accent_choice), savedTokens_(t),
          savedInPane_(g_in_pane), savedDiffers_(g_pane_palette_differs),
          savedDrawPalette_(g_pane_draw_palette),
          wantedPalette_(!palette.empty() && hanabi::theme_presets::find(palette)
                             ? palette
                             : m == g_mode ? g_preset
                                           : std::string(m == Mode::Dark ? "dark" : "light")),
          active_(look_for_preset(wantedPalette_).mode != g_mode ||
                  accent != g_accent_choice || wantedPalette_ != g_preset) {
        g_in_pane = true;
        // An inactive scope keeps its parent's palette, so it differs from
        // chrome exactly when the parent does. An active one is treated as
        // differing even when it lands back on chrome: wrapping is always
        // correct, and that nesting is rare enough not to price.
        g_pane_palette_differs = savedDiffers_ || active_;
        if (!active_) return;
        g_pane_draw_palette.reset();
        (void)m;
        g_mode = look_for_preset(wantedPalette_).mode;
        g_preset = wantedPalette_;
        g_accent_choice = accent;
        t = tokens_for(g_preset);
        apply_custom();
    }
    ~PaneScope() {
        g_in_pane = savedInPane_;
        g_pane_palette_differs = savedDiffers_;
        g_pane_draw_palette = savedDrawPalette_;
        if (!active_) return;
        g_mode = savedMode_;
        g_preset = savedPalette_;
        g_accent_choice = savedAccent_;
        t = savedTokens_;
    }
    PaneScope(const PaneScope&) = delete;
    PaneScope& operator=(const PaneScope&) = delete;
    [[nodiscard]] bool active() const { return active_; }

   private:
    Mode savedMode_;
    std::string savedPalette_;
    std::string savedAccent_;
    Tokens savedTokens_;
    bool savedInPane_;
    bool savedDiffers_;
    std::shared_ptr<const DrawPalette> savedDrawPalette_;
    std::string wantedPalette_;
    bool active_;
};

// The palette a draw closure was built under, restored while it runs.
//
// Components built inside a PaneScope carry their colours as values, so
// they were always the pane's. A draw closure isn't built that way: it
// runs during the render pass, long after every scope has ended, and
// anything it reads from theme:: then is the chrome palette -- a light
// pane's chevrons, rails, header icons and composer glyphs all came out
// dark beside its own light bubble. ui/div.h wraps the closures a
// differently themed pane builds in one of these, sharing the scope's one
// capture, which makes the fix the default rather than a colour each call
// site has to remember. A pane wearing the chrome palette needs no wrap.
inline bool in_pane() { return g_in_pane; }
inline bool pane_palette_differs() { return g_pane_palette_differs; }
inline DrawPalette capture_draw_palette() {
    return {g_mode, g_preset, g_accent_choice, t};
}
// One capture for the whole pane scope, made when its first closure needs
// it. A palette is a couple of kilobytes of resolved tokens, and capturing
// it per widget was the largest byte traffic in a thread frame.
inline std::shared_ptr<const DrawPalette> shared_draw_palette() {
    if (!g_pane_draw_palette)
        g_pane_draw_palette =
            std::make_shared<const DrawPalette>(capture_draw_palette());
    return g_pane_draw_palette;
}
class DrawScope {
   public:
    explicit DrawScope(const DrawPalette& palette)
        : savedMode_(g_mode), savedPreset_(g_preset),
          savedAccent_(g_accent_choice), savedTokens_(t),
          savedInPane_(g_in_pane), savedDiffers_(g_pane_palette_differs),
          savedDrawPalette_(g_pane_draw_palette) {
        g_mode = palette.mode;
        g_preset = palette.preset;
        g_accent_choice = palette.accent;
        t = palette.tokens;
        g_in_pane = true;
        g_pane_palette_differs = true;
        g_pane_draw_palette.reset();
    }
    ~DrawScope() {
        g_mode = savedMode_;
        g_preset = savedPreset_;
        g_accent_choice = savedAccent_;
        t = savedTokens_;
        g_in_pane = savedInPane_;
        g_pane_palette_differs = savedDiffers_;
        g_pane_draw_palette = savedDrawPalette_;
    }
    DrawScope(const DrawScope&) = delete;
    DrawScope& operator=(const DrawScope&) = delete;

   private:
    Mode savedMode_;
    std::string savedPreset_, savedAccent_;
    Tokens savedTokens_;
    bool savedInPane_;
    bool savedDiffers_;
    std::shared_ptr<const DrawPalette> savedDrawPalette_;
};

inline const char* accent_label(const std::string& key) {
    for (const Swatch& s : kAccentSwatches)
        if (key == s.key) return s.label;
    return "";
}
inline Color accent_color(const std::string& key, Mode m) {
    for (const Swatch& s : kAccentSwatches)
        if (key == s.key) return m == Mode::Light ? s.light : s.dark;
    return t.accent;
}
inline const std::string& highlight_choice() { return g_highlight_choice; }

inline Mode mode() { return g_mode; }
inline void toggle_mode() {
    set_mode(g_mode == Mode::Dark ? Mode::Light : Mode::Dark);
}

// ---------------------------------------------------------------------------
// Named accessors. Every color used by the app is exposed as a function that
// reads the ACTIVE token set, so a runtime theme swap is reflected everywhere
// without touching any call site. Call as `theme::sidebar_bg()`.
// ---------------------------------------------------------------------------
// Alpha-composite `fg` (which may be translucent) OVER opaque `bg`, returning
// an OPAQUE color. Needed because the sokol_gl default pipeline used for UI
// rect fills has alpha blending disabled (afterhours gap #13): a low-alpha
// custom_background renders fully opaque instead of tinting. Pre-blending here
// gives us the color that real src-over blending would have produced, so a
// "soft tint" chip reads as a subtle pill (not a saturated solid block).
inline Color over(Color fg, Color bg) {
    const float a = fg.a / 255.0f;
    auto mix = [a](unsigned char f, unsigned char b) -> unsigned char {
        float v = f * a + b * (1.0f - a);
        if (v < 0.0f) v = 0.0f;
        if (v > 255.0f) v = 255.0f;
        return static_cast<unsigned char>(v + 0.5f);
    };
    return Color{mix(fg.r, bg.r), mix(fg.g, bg.g), mix(fg.b, bg.b), 255};
}


// Composite at an exact opacity rather than through an alpha byte. This is
// the function a flat fill should go through: 6% isn't representable in 8
// bits, and the difference is a whole channel on the sidebar.
inline Color over_opacity(Rgb fg, Color ground, double o) {
    return color::to_color(color::tinted(fg, color::from_color(ground), o));
}
inline Color over_opacity(Rgb fg, Rgb ground, double o) {
    return color::to_color(color::tinted(fg, ground, o));
}
inline Color over_opacity(Color fg, Color ground, double o) {
    return over_opacity(color::from_color(fg), ground, o);
}

inline bool is_dark() { return t.resolved.dark; }
inline const ResolvedColors& resolved() { return t.resolved; }
inline const DeclaredColors& declared() { return t.resolved.declared; }
inline const ThemeRoles& roles() { return t.resolved.roles; }
inline Color canvas() { return color::to_color(roles().canvas); }
inline Color rail() { return color::to_color(roles().rail); }
inline Color header() { return color::to_color(roles().header); }
inline Color dock() { return color::to_color(roles().dock); }
inline Color field() { return color::to_color(roles().field); }
inline Color send_disc() { return color::to_color(roles().send); }
inline Color send_ink() { return color::to_color(roles().send_ink); }
inline Color role_border() { return color::to_color(roles().border); }
inline Color surface() { return color::to_color(roles().tab); }
inline Color accent_surface() { return color::to_color(roles().user); }
inline Color elevated() { return color::to_color(roles().bot); }
inline Color highlight() { return color::to_color(declared().highlight); }
inline Color warning() { return color::to_color(declared().warning); }
inline Color success() { return color::to_color(declared().success); }
inline Color danger() { return color::to_color(declared().danger); }
inline Color muted_declared() { return color::to_color(declared().muted); }
inline Color text_tertiary() { return t.text_faint; }
inline Color accent_fill() { return color::to_color(resolved().accent_fill); }
inline Color danger_fill() { return color::to_color(resolved().danger_fill); }
inline Color highlight_fill() { return color::to_color(resolved().highlight_fill); }
inline Color on_accent() { return color::to_color(resolved().on_accent); }
inline Color switch_off_track() { return color::to_color(resolved().switch_off_track); }
inline Color switch_off_knob() { return color::to_color(resolved().switch_off_knob); }
inline Color chip_on_ink() { return color::to_color(resolved().chip_on_ink); }
inline const GroundOpacities& grounds() { return resolved().grounds; }

// Chrome pins furniture to the app theme; the active palette is the pane's.
inline ShellColors shell() { return shell_for(roles()); }
inline ShellColors chrome_shell() {
    return shell_for(g_chrome.resolved.roles);
}

// Translucent tokens, composited on the ground a call site actually has.
// Selection behaves three ways and they're all named here, because flattening
// them into one is the easy mistake: a row draws accent 25% and hover never
// stacks on it, a catalog row overlays the button wash so hover does stack,
// and a catalog plain button has no selected background at all — its wash is
// max(state wash, 25%) in text colour, or danger for a destructive one.
inline Color hairline_on(Color ground) {
    return over_opacity(resolved().text_secondary, ground, opacity::kSeparator);
}
inline Color tertiary_on(Color ground) {
    return over_opacity(roles().stamp, ground, resolved().tertiary_alpha);
}
inline Color row_hover_on(Color ground) {
    return over_opacity(roles().tab_ink, ground, opacity::kRowHover);
}
inline double button_hover_opacity() {
    return color::luminance(roles().canvas) <=
                   color::kDirectionFlipLuminance
               ? opacity::kButtonHoverDarkPane
               : opacity::kButtonHoverLightPane;
}
inline Color button_hover_on(Color ground) {
    return over_opacity(roles().tab_ink, ground, button_hover_opacity());
}
inline Color button_press_on(Color ground) {
    return over_opacity(roles().tab_ink, ground, 0.22);
}
inline Color selected_on(Color ground) {
    return over_opacity(roles().stripe, ground, opacity::kSelected);
}
inline Color catalog_plain_wash_on(Color ground, double state_wash, bool selected,
                                   bool destructive_button = false) {
    return over_opacity(destructive_button ? declared().danger
                                           : roles().tab_ink,
                        ground,
                        std::max(state_wash, selected ? opacity::kSelected : 0.0));
}
inline Color queued_card_on(Color ground) {
    return over_opacity(roles().stripe, ground, opacity::kQueuedCard);
}
inline Color queued_bubble_on(Color ground) {
    return over_opacity(roles().user, ground, opacity::kQueuedBubble);
}
inline Color scrim_on(Color ground) {
    return over_opacity(color::kBlack, ground,
                        is_dark() ? opacity::kScrimDark : opacity::kScrimLight);
}
inline Color well_on(Color ground) {
    return over_opacity(roles().tab_ink, ground, opacity::kSearchFieldGround);
}
inline Color field_border_on(Color ground, bool focused = false) {
    return focused ? color::to_color(roles().stripe)
                   : over_opacity(resolved().text_secondary, ground,
                                  opacity::kFieldBorder);
}
inline Color transcript_row_card_on(Color ground) {
    return over_opacity(roles().tab, ground, opacity::kTranscriptRowCard);
}
// A wash that keeps its alpha, for a surface whose backdrop is the field
// itself. The *_on helpers above pre-composite over a known flat ground,
// which is right on an opaque card and wrong over a lamp: the composite
// punches a flat patch into the field and the reader sees the rectangle
// rather than the row. Shapes blend src-over in this renderer
// (afterhours_gaps.md #96), so the alpha can simply travel.
inline Color wash(Rgb ink, double o) { return color::to_color(ink, o); }
inline Color wash(Color ink, double o) {
    return wash(color::from_color(ink), o);
}
inline Color row_card_fill() {
    return wash(roles().tab, opacity::kTranscriptRowCard);
}
inline Color thinking_fill() { return wash(roles().tab, 0.50); }
inline Color queued_bubble_fill() {
    return wash(roles().user, opacity::kQueuedBubble);
}
inline Color row_hover_wash() { return wash(roles().tab_ink, opacity::kRowHover); }
inline Color selected_wash() { return wash(roles().stripe, opacity::kSelected); }
// An expanded tool panel's total share. The reference stacks a derived
// body layer over the 0.60 card and a derived code layer over that, each
// halfway to opaque or its AA floor, whichever is larger; hanabi's panel
// stands straight on the field under its header, so it wears the code
// layer's effective share in one fill.
inline double tool_code_share() {
    const auto& ro = roles();
    const double body = std::max(
        (1.0 + opacity::kTranscriptRowCard) / 2.0,
        color::bubble_opacity(ro.tab_ink, ro.canvas, ro.canvas));
    return std::max((1.0 + body) / 2.0,
                    color::bubble_opacity(
                        ro.tab_ink, color::from_color(t.code_bg), ro.canvas));
}
inline Color dock_focus_wash_on(Color ground) {
    return over_opacity(roles().stripe, ground,
                        opacity::kComposerDockFocusWash);
}
inline Color segment_selected_on(Color ground) {
    return over_opacity(roles().stripe, ground, opacity::kSegmentSelected);
}
inline Color segment_border_on(Color ground) {
    return over_opacity(roles().stripe, ground, opacity::kSegmentBorder);
}
inline Color keycap_fill_on(Color ground, Rgb tint) {
    return over_opacity(tint, ground, opacity::kBanner);
}
inline Color keycap_border_on(Color ground, Rgb tint) {
    return over_opacity(tint, ground, 0.40);
}

inline Rgb tone_rgb(Tone tone) { return tone_declared(declared(), tone); }
inline Color tone_color(Tone tone) { return color::to_color(tone_rgb(tone)); }
inline Color tinted_pill_ink(Tone tone) {
    return color::to_color(resolved().tones[static_cast<std::size_t>(tone)].tinted_ink);
}
// An ink corrected for the surfaces a pill can actually sit on, where the
// surface alone isn't the honest answer.
inline Color tinted_pill_ink_on(Tone tone, std::span<const Color> grounds) {
    std::array<Rgb, 4> surfaces{};
    const std::size_t n = std::min(grounds.size(), surfaces.size());
    for (std::size_t i = 0; i < n; ++i) surfaces[i] = color::from_color(grounds[i]);
    return color::to_color(color::ink_on_tint(
        tone_rgb(tone), std::span(surfaces).first(n), opacity::kTintedPillOn));
}
inline Color filled_pill(Tone tone) {
    return color::to_color(resolved().tones[static_cast<std::size_t>(tone)].filled);
}
inline Color tinted_pill_fill_on(Tone tone, Color ground, bool on = true) {
    return over_opacity(tone_rgb(tone), ground,
                        on ? opacity::kTintedPillOn : opacity::kTintedPillOff);
}
inline Color tinted_pill_border_on(Tone tone, Color ground, bool on = true) {
    return over_opacity(tone_rgb(tone), ground,
                        (on ? opacity::kTintedPillOn : opacity::kTintedPillOff) *
                            opacity::kTintedPillBorderMultiple);
}
inline Color banner_on(Tone tone, Color ground) {
    return over_opacity(tone_rgb(tone), ground, opacity::kBanner);
}
inline Color status_tint_on(Tone tone, Color ground) {
    return over_opacity(tone_rgb(tone), ground, opacity::kStatusTint);
}
inline Color element_container_on(Tone tone, Color ground) {
    return over_opacity(tone_rgb(tone), ground, opacity::kElementContainerTone);
}

// Three chip treatments exist and a strip toggle makes a fourth. A catalog
// chip is solid accent fill when on; the design chip is accent 16% with a
// corrected ink and no fill when off; a strip toggle fills the whole capsule
// with the send-disc violet under white.
inline Color catalog_chip_off_on(Color ground) {
    return over_opacity(resolved().text_secondary, ground, opacity::kStatusTint);
}
inline Color catalog_chip_off_border_on(Color ground) {
    return over_opacity(resolved().text_secondary, ground,
                        opacity::kCatalogChipOffBorder);
}
inline Color design_chip_on_on(Color ground) {
    return over_opacity(roles().stripe, ground, opacity::kChipFill);
}

// A filled button keeps its label at full strength while pressed and moves
// its plate instead: white 10% on hover, black 22% on press. Disabled, the
// fill is 35% and the label 55%, both translucent.
inline Color filled_hover(Rgb fill) {
    return color::to_color(color::tinted(color::kWhite, fill,
                                         opacity::kFilledHoverWhite));
}
inline Color filled_press(Rgb fill) {
    return color::to_color(color::tinted(color::kBlack, fill,
                                         opacity::kFilledPressBlack));
}
inline Color primary_hover() { return filled_hover(resolved().accent_fill); }
inline Color primary_press() { return filled_press(resolved().accent_fill); }
inline Color destructive_hover() { return filled_hover(resolved().danger_fill); }
inline Color destructive_press() { return filled_press(resolved().danger_fill); }
inline Color highlight_hover() { return filled_hover(resolved().highlight_fill); }
inline Color disabled_fill_on(Rgb fill, Color ground) {
    return over_opacity(fill, ground, opacity::kDisabledFilledFill);
}
inline Color disabled_filled_label() {
    return color::to_color(resolved().on_accent, opacity::kDisabledFilledLabel);
}
// The round icon button's disabled circle and glyph, over a known ground.
inline Color round_icon_disabled_on(Color ground) {
    return over_opacity(resolved().text_secondary, ground,
                        opacity::kRoundIconDisabledCircle);
}
inline Color round_icon_disabled_glyph_on(Color circle) {
    return over_opacity(color::kWhite, circle,
                        opacity::kRoundIconDisabledGlyph);
}

inline Color window_bg() { return t.window_bg; }
inline Color sidebar_bg() { return t.sidebar_bg; }
inline Color panel_bg() { return t.panel_bg; }
inline Color panel_bg_2() { return t.panel_bg_2; }
inline Color border() { return t.border; }
inline Color border_soft() { return t.border_soft; }
inline Color section_header_bg() { return t.section_header_bg; }
inline Color divider() { return t.divider; }
inline Color text_primary() { return t.text_primary; }
inline Color text_secondary() { return t.text_secondary; }
inline Color text_faint() { return t.text_faint; }


inline Color ask_action_fill() { return t.panel_bg_2; }

inline Color ask_action_disabled_fill() {
    // Nothing. disabled_bg was a step darker, so the primary kept a
    // filled slab when it went off and its ink crept over 6:1 -- and
    // even the card's own colour came back darker, because the widget
    // dims a disabled background on its way out. The hairline holds
    // the shape instead.
    return Color{0, 0, 0, 0};
}

// Disabled still has to be read: the reader needs to know which answer the
// backend won't take. The general disabled token measured 3.5:1 on this
// card, while secondary text stays above 4.5:1 and well below the enabled
// label beside it.
inline Color ask_action_disabled_ink() {
    return t.text_secondary;
}

// An enabled unfilled ask action (Decline, Deny, Next) reads as text on the
// card, so it takes the primary ink in both themes. The light theme used
// mutedText, which is 4.9:1 as a flat colour on the card but renders at
// 4.26:1 at the label's size (antialiased strokes never reach full ink) --
// under the 4.5 bar scripts/ask_contrast_gate.py holds every enabled label to.
inline Color ask_action_enabled_ink() { return t.text_primary; }

inline Color ask_caveat_ink() { return t.text_secondary; }
inline Color empty_state_text() { return t.empty_state_text; }
inline Color accent() { return t.accent; }
inline Color accent_soft() { return t.accent_soft; }
inline Color find_match() { return t.find_match; }
inline Color selection_bg() { return t.selection_bg; }
inline Color link() { return t.link; }
// A link inside a message wears the authored accent, not the quieted
// link ink the chrome uses: the reference's transcript film reads
// #3B9EDB on dark and #0B5C8A on light, which are the slots themselves.
inline Color message_link() { return color::to_color(declared().accent); }
inline Color button_primary() { return t.button_primary; }
inline Color button_secondary() { return t.button_secondary; }
inline Color hover_bg() { return t.hover_bg; }
inline Color selected_bg() { return t.selected_bg; }

// Hover fill PRE-COMPOSITED over a given backdrop. The hover_bg token is a
// low-alpha wash (e.g. white @ a=16), but the UI rect fill can't alpha-blend
// (afterhours gap #13) — passing the raw token makes the sgl default pipeline
// render it as a harsh near-opaque flash instead of a subtle highlight. So a
// hovered surface must pass hover_over(<its own background>) to get the
// intended subtle lift. Every hoverable surface should use this with the SAME
// color it fills with normally (sidebar rows → sidebar_bg, digest cards →
// panel_bg_2, etc.) so the hover reads as a gentle brighten of that surface.
inline Color hover_over(Color backdrop) { return row_hover_on(backdrop); }
inline Color row_separator() { return t.row_separator; }
inline Color focus_ring() { return t.focus_ring; }
inline Color disabled_bg() { return t.disabled_bg; }
inline Color disabled_text() { return t.disabled_text; }
inline Color destructive() { return t.destructive; }
inline Color dot() { return t.dot; }
inline Color role_user() { return t.role_user; }
inline Color role_assistant() { return t.role_assistant; }
inline Color role_system() { return t.role_system; }
inline Color role_tool() { return t.role_tool; }
inline Color bubble_user_bg() { return t.bubble_user_bg; }
inline Color bubble_assistant_bg() { return t.bubble_assistant_bg; }
inline Color bubble_other_bg() { return t.bubble_other_bg; }
inline Color code_bg() { return t.code_bg; }
inline Color syntax_keyword() { return t.syntax_keyword; }
inline Color syntax_type() { return t.syntax_type; }
inline Color syntax_string() { return t.syntax_string; }
inline Color syntax_comment() { return t.syntax_comment; }
inline Color syntax_number() { return t.syntax_number; }
inline Color syntax_punct() { return t.syntax_punct; }
inline Color syntax_plain() { return t.syntax_plain; }
inline Color syntax_function() { return t.syntax_function; }
inline Color syntax_property() { return t.syntax_property; }
inline Color status_active() { return t.status_active; }
inline Color status_idle() { return t.status_idle; }
inline Color status_archived() { return t.status_archived; }
inline Color status_blocked() { return t.status_blocked; }
inline Color status_review() { return t.status_review; }

// The diff pair. Red and green are the status hues every other surface
// already uses; blue and orange are for readers who can't tell that pair
// apart, which is most colour-vision deficiency. Those two are fixed
// rather than derived from the theme, because a custom accent could be
// green and quietly undo the whole point. Both steps clear 6.9:1 on
// their ground, and the signs stay in the text either way, so colour is
// never the only thing saying which way a line went.
inline Color diff_added(bool blue_orange) {
    if (!blue_orange) return t.status_review;
    return is_dark() ? Color{121, 184, 255, 255} : Color{5, 80, 174, 255};
}
inline Color diff_removed(bool blue_orange) {
    if (!blue_orange) return t.status_blocked;
    return is_dark() ? Color{255, 171, 112, 255} : Color{149, 56, 0, 255};
}

// Tag chip colors.
inline Color tag_blocked_fg() { return t.tag_blocked_fg; }
inline Color tag_blocked_bg() { return t.tag_blocked_bg; }
inline Color tag_ready_fg() { return t.tag_ready_fg; }
inline Color tag_ready_bg() { return t.tag_ready_bg; }
inline Color tag_done_fg() { return t.tag_done_fg; }
inline Color tag_done_bg() { return t.tag_done_bg; }

// Modal/overlay scrim — the dim wash drawn behind settings/composer sheets.
// Pre-blend it over the backdrop with over() since the fill can't alpha-blend
// (gap #13): e.g. with_custom_background(theme::over(theme::scrim(), bg)).
inline Color scrim() {
    return color::to_color(color::kBlack,
                           is_dark() ? opacity::kScrimDark : opacity::kScrimLight);
}

}  // namespace theme

// ---------------------------------------------------------------------------
// Typography: four chrome steps, two weights, and the exceptions.
//
// Caption 10, body 12, title 16, large title 20, in regular and semibold.
// Transcript prose sits outside that ramp at 13 with headings at 20/17/15/13,
// the composer strip keeps 11pt labels because its fit ladder was measured
// against them, and glyphs may use 8 and 18 because glyphs aren't type. The
// point values live in design_tokens.h; what's here is the same ramp converted
// to the selected face's fontstash pixel height, which is what set_point_scale
// does and why these aren't constants.
//
// The older names below the canonical ones are aliases, and each one lands
// where its call sites actually sit rather than on the nearest number. SM was
// 11 and carried most of the app's chrome, so it's chrome body now and the
// strip's own sites name STRIP_LABEL instead. TITLE named a digest card's
// title in an 18pt row, which is a row title at 12 and not the 16pt title
// step. MICRO, NANO, CHIP and LABEL were all captions at four different sizes.
// A new call site should use a canonical name.
namespace theme {
namespace type {
constexpr float CAPTION_PT = type_scale::kCaption;
constexpr float CHROME_BODY_PT = type_scale::kBody;
constexpr float HEADING_PT = type_scale::kTitle;
constexpr float LARGE_TITLE_PT = type_scale::kLargeTitle;
constexpr float INPUT_PT = type_scale::kInput;
constexpr float CODE_PT = type_scale::transcript::kCodeBlock;
constexpr float STRIP_LABEL_PT = type_scale::kStripLabel;
constexpr float DESIGN_BUTTON_PT = type_scale::kDesignButtonLabel;
constexpr float MINI_TAB_TITLE_PT = type_scale::kMiniTabTitle;
constexpr float KEYCAP_PT = type_scale::kKeycap;
constexpr float TABLE_HEADER_PT = type_scale::transcript::kTableHeader;
constexpr float TABLE_BODY_PT = type_scale::transcript::kTableBody;

constexpr float BODY_PT = type_scale::transcript::kBody;  // prose, not chrome
constexpr float H1_PT = LARGE_TITLE_PT;
constexpr float LG_PT = HEADING_PT;
constexpr float TITLE_PT = CHROME_BODY_PT;
constexpr float ROW_PT = CHROME_BODY_PT;
constexpr float LIST_ROW_PT = CHROME_BODY_PT;
constexpr float MD_PT = CHROME_BODY_PT;
constexpr float SUBROW_PT = CODE_PT;
constexpr float SM_PT = CHROME_BODY_PT;
constexpr float LABEL_PT = CAPTION_PT;
constexpr float XS_PT = CAPTION_PT;
constexpr float CHIP_PT = CAPTION_PT;
constexpr float MICRO_PT = CAPTION_PT;
constexpr float NANO_PT = CAPTION_PT;

inline float CAPTION = CAPTION_PT;
inline float CHROME_BODY = CHROME_BODY_PT;
inline float HEADING = HEADING_PT;
inline float LARGE_TITLE = LARGE_TITLE_PT;
inline float INPUT = INPUT_PT;
inline float CODE = CODE_PT;
inline float STRIP_LABEL = STRIP_LABEL_PT;
inline float DESIGN_BUTTON = DESIGN_BUTTON_PT;
inline float MINI_TAB_TITLE = MINI_TAB_TITLE_PT;
inline float KEYCAP = KEYCAP_PT;
inline float TABLE_HEADER = TABLE_HEADER_PT;
inline float TABLE_BODY = TABLE_BODY_PT;
inline float BODY = BODY_PT;
inline float H1 = H1_PT;
inline float LG = LG_PT;
inline float TITLE = TITLE_PT;
inline float ROW = ROW_PT;
inline float LIST_ROW = LIST_ROW_PT;
inline float MD = MD_PT;
inline float SUBROW = SUBROW_PT;
inline float SM = SM_PT;
inline float LABEL = LABEL_PT;
inline float XS = XS_PT;
inline float CHIP = CHIP_PT;
inline float MICRO = MICRO_PT;
inline float NANO = NANO_PT;

constexpr auto REGULAR = afterhours::colors::FontWeight::Regular;
constexpr auto EMPHASIS = afterhours::colors::FontWeight::SemiBold;
inline float g_point_scale = 1.0f;
inline float point_scale() { return g_point_scale; }
// The chrome face's own conversion, before any scope moved the ramp, and
// the text factor of the pane being built (window zoom, times a mini
// window's 90% where one applies). They are separate facts on purpose:
// inside a bubble the ramp carries the message face's ratio times the zoom
// times that side's size, so no arithmetic on point_scale() alone can get
// back to "12pt chrome" or "12pt code at this zoom". A scope that zooms
// text sets the factor; everything else reads it.
inline float g_chrome_point_scale = 1.0f;
inline float g_text_factor = 1.0f;
inline float chrome_point_scale() { return g_chrome_point_scale; }
inline float text_factor() { return g_text_factor; }
inline void set_chrome_point_scale(float scale) { g_chrome_point_scale = scale; }
inline void set_text_factor(float factor) { g_text_factor = factor; }
// Points to the pixel height fontstash wants. A bare number here is not a
// size anyone chose -- raw 11 draws 8.5pt in the chrome face -- so every
// call site that isn't reading a ramp token goes through one of these.
//   points        the ramp as it stands (zoomed inside the column)
//   chrome_points chrome, whatever scope the caller happens to sit in
//   text_points   chrome face at the pane's text factor: the queue, the
//                 question dock and the composer, which live outside the
//                 column's scope but scale with its prose
//   mono_points   the code face at the pane's text factor, in its own
//                 metrics; code never takes a side's size
//   mono_chrome_points  the code face where zoom must not reach it
inline float points(float pt) { return pt * g_point_scale; }
inline float chrome_points(float pt) { return pt * g_chrome_point_scale; }
inline float text_points(float pt) { return pt * g_chrome_point_scale * g_text_factor; }
inline float mono_points(float pt) {
    return pt * hanabi::fonts::mono_point_scale() * g_text_factor;
}
inline float mono_chrome_points(float pt) {
    return pt * hanabi::fonts::mono_point_scale();
}
// A code request, as opposed to monospaced digits. The reader's code size
// is a ratio over 13, so every code surface rounds through it; a timestamp
// or badge doesn't grow because somebody picked larger code.
inline float code_points(float requested) {
    return std::round(requested * g_text_factor *
                      hanabi::fonts::code_resolved_points() /
                      type_scale::kCodeReferenceSize) *
           hanabi::fonts::mono_point_scale();
}
inline float code_chrome_points(float requested) {
    return type_scale::code_size(requested,
                                 hanabi::fonts::code_resolved_points()) *
           hanabi::fonts::mono_point_scale();
}
inline void set_point_scale(float scale) {
    g_point_scale = scale;
    CAPTION = CAPTION_PT * scale;
    CHROME_BODY = CHROME_BODY_PT * scale;
    HEADING = HEADING_PT * scale;
    LARGE_TITLE = LARGE_TITLE_PT * scale;
    INPUT = INPUT_PT * scale;
    CODE = CODE_PT * scale;
    STRIP_LABEL = STRIP_LABEL_PT * scale;
    DESIGN_BUTTON = DESIGN_BUTTON_PT * scale;
    MINI_TAB_TITLE = MINI_TAB_TITLE_PT * scale;
    KEYCAP = KEYCAP_PT * scale;
    TABLE_HEADER = TABLE_HEADER_PT * scale;
    TABLE_BODY = TABLE_BODY_PT * scale;
    BODY = BODY_PT * scale;
    H1 = H1_PT * scale;
    LG = LG_PT * scale;
    TITLE = TITLE_PT * scale;
    ROW = ROW_PT * scale;
    LIST_ROW = LIST_ROW_PT * scale;
    MD = MD_PT * scale;
    SUBROW = SUBROW_PT * scale;
    SM = SM_PT * scale;
    LABEL = LABEL_PT * scale;
    XS = XS_PT * scale;
    CHIP = CHIP_PT * scale;
    MICRO = MICRO_PT * scale;
    NANO = NANO_PT * scale;
}

// A transcript heading at the current face scale. Levels 5 and 6 aren't
// headings in hanabi, so this clamps rather than inventing two more steps.
inline float transcript_heading(int level) {
    const int held = level < 1 ? 1 : (level > 4 ? 4 : level);
    return type_scale::transcript::kHeading[static_cast<std::size_t>(held - 1)] *
           g_point_scale;
}
}  // namespace type

namespace chrome {
constexpr float SPACE_0 = space::kXxs;
constexpr float SPACE_1 = space::kXs;
constexpr float SPACE_2 = space::kS;
constexpr float SPACE_3 = space::kM;
constexpr float SPACE_4 = space::kL;
constexpr float SPACE_6 = space::kXl;
constexpr float SPACE_8 = space::kXxl;
// The comfortable side, which is what the sites reading this actually size.
// The floor is control_tokens::kHitFloor, and controls already at 28 don't
// shrink to meet it.
constexpr float HIT = control_tokens::kHitComfortable;
constexpr float ROW = 32.0f;
constexpr float RADIUS = radius::kElement;
constexpr float HAIRLINE = stroke::kHairline;

// The window's surfaces by role, read from the active palette. The reference
// has no luminance ladder here: its rail is lighter than its window in the
// dark default, and structure is carried by the hairline and the two named
// surfaces.
inline Color titlebar() { return window_bg(); }
inline Color sidebar() { return sidebar_bg(); }
inline Color content() { return panel_bg(); }
inline Color raised() { return panel_bg_2(); }
inline Color divider() { return theme::divider(); }
inline Color selected_on(Color backdrop) { return theme::selected_on(backdrop); }

// The bed and the stage come from the app theme, whatever pane is up. A tab
// bar doesn't: pass the selected pane's canvas to theme::shell_for().
inline Color bed() { return color::to_color(chrome_shell().bed); }
inline Color stage() { return color::to_color(chrome_shell().stage); }

inline Color attention_fill(Color backdrop) {
    return over_opacity(declared().danger, backdrop,
                        mode() == Mode::Dark ? 28.0 / 255.0 : 20.0 / 255.0);
}
}  // namespace chrome

// Real rendered width (logical px) of `s` at font size `px`, measured against
// the SAME active font draw_text uses (fontstash bounds). Replaces the
// per-glyph width ESTIMATES that left trailing gaps — e.g. a fixed-width
// right-aligned time column meant the star sat flush to the COLUMN edge, not
// the text, and the status activity dot floated in the gutter left of the
// count. Falls back to a conservative per-glyph estimate only if the font
// context isn't ready yet (very first frame / headless before font load).
// WCAG luminance and contrast for an 8-bit colour, over the one
// implementation in color_math.h.
inline double relative_luminance(Color c) {
    return color::luminance(color::from_color(c));
}
inline double contrast_ratio(Color a, Color b) {
    return color::contrast(color::from_color(a), color::from_color(b));
}

// The hairline for a RAISED surface (panel_bg_2: the ask card, Home's cards,
// the loading skeleton). `border` is the reference's "mutedText 20 % on
// nightSky" -- derived over the WINDOW, where it reads -- and on panel_bg_2
// it measures ~1.05:1, so a field, an unfilled button or a card drawn there
// with it had no visible edge at all. This is mutedText blended over
// panel_bg_2 just far enough to reach 3:1, the non-text contrast bar (WCAG
// 1.4.11): the lightest such step, so the outline is visible and no louder.
// Derived, not declared, so every palette (and a custom one) gets the same
// guarantee; cached on its two inputs because it is read per element per frame.
inline Color border_raised() {
    constexpr double kNonText = 3.0;
    struct Memo {
        Color ground{}, ink{}, out{};
        bool set = false;
    };
    static Memo memo;
    const Color ground = panel_bg_2();
    const Color ink = text_secondary();
    const auto same = [](Color a, Color b) {
        return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
    };
    if (memo.set && same(memo.ground, ground) && same(memo.ink, ink)) return memo.out;
    Color out = ink;
    for (int pct = 1; pct <= 100; ++pct) {
        const auto ch = [&](unsigned char f, unsigned char g) {
            return static_cast<unsigned char>(std::lround(
                g + (static_cast<double>(f) - g) * pct / 100.0));
        };
        const Color c{ch(ink.r, ground.r), ch(ink.g, ground.g), ch(ink.b, ground.b), 255};
        if (contrast_ratio(c, ground) >= kNonText) {
            out = c;
            break;
        }
    }
    memo = Memo{ground, ink, out, true};
    return out;
}

// A colour as a fill under white text, at the 4.5:1 bar a filled pill uses.
// The search itself is color::deepened().
inline Color deepened_for_white_text(Color c) {
    Color out = color::to_color(color::deepened(color::from_color(c), 4.5));
    out.a = c.a;
    return out;
}

// The one colour a count is badged on, whichever shelf row it sits on: the
// theme's attention colour as a filled pill. The dark default's #FC6C05 lands
// on #C35304; the light default's #8A5A00 already clears white and is left as
// declared. This read the system role while highlight and warning were still
// one slot, which would have turned every badge violet.
inline Color attention_badge() { return filled_pill(Tone::Warning); }

// Ink for text sitting ON a filled swatch: white unless the fill is light
// enough that white would wash out, then the darkest ink. Rec. 709 luma,
// the same rule the reference's filled pill follows (white on a deepened
// fill).
inline Color on_fill(Color fill) {
    const float luma = (0.2126f * static_cast<float>(fill.r) +
                        0.7152f * static_cast<float>(fill.g) +
                        0.0722f * static_cast<float>(fill.b)) /
                       255.0f;
    return luma > 0.62f ? Color{16, 16, 20, 255} : Color{255, 255, 255, 255};
}

inline float text_px(
    std::string_view s, float px,
    afterhours::colors::FontWeight weight =
        afterhours::colors::FontWeight::Regular) {
    if (s.empty()) return 0.0f;
    constexpr std::size_t kAdvanceEntries = 1024;
    static hanabi::text::TextKeyCache<float> memo(kAdvanceEntries);
    const float weightKey = static_cast<float>(static_cast<int>(weight));
    if (const float* hit = memo.find(s, px, weightKey)) {
        hanabi::prof::tick("cache.advance_hit");
        return *hit;
    }
    hanabi::prof::tick("text.text_px_uncached");
    // Only a miss needs a C string for the backend; a hit views the text.
    const std::string owned(s);
    float w = hanabi::atlas::check(
        s, px, hanabi::fonts::measure_advance(owned.c_str(), px, weight));
    if (w > 0.0f) {
        memo.put(s, px, weightKey, w);
        hanabi::prof::gauge("cache.advance_entries", memo.size());
        return w;
    }
    return static_cast<float>(s.size()) * px * 0.5f;
}
inline float text_px(
    const char* s, float px,
    afterhours::colors::FontWeight weight =
        afterhours::colors::FontWeight::Regular) {
    return s == nullptr ? 0.0f : text_px(std::string_view(s), px, weight);
}

// The advance of `s` in the MONO face at `px` -- for a fence chip that draws
// its glyphs in "mono" and must hug them, not the UI face's version of them.
// Memoised like text_px, keyed apart from it.
inline float text_px_mono(
    std::string_view s, float px,
    afterhours::colors::FontWeight weight =
        afterhours::colors::FontWeight::Regular) {
    if (s.empty()) return 0.0f;
    constexpr std::size_t kEntries = 256;
    static hanabi::text::TextKeyCache<float> memo(kEntries);
    // Apart from every FontWeight key, and carrying the face's scale so a
    // code-face change can't be served the old face's advances.
    const float kMonoKey = 1000.0f + hanabi::fonts::mono_point_scale() +
                           10.0f * static_cast<float>(static_cast<int>(weight));
    if (const float* hit = memo.find(s, px, kMonoKey)) return *hit;
    const std::string owned(s);
    const float w = hanabi::atlas::check(
        s, px,
        hanabi::fonts::measure_advance_in("mono", owned.c_str(), px, weight));
    if (w > 0.0f) {
        memo.put(s, px, kMonoKey, w);
        return w;
    }
    return static_cast<float>(s.size()) * px * 0.6f;
}
inline float text_px_mono(
    const char* s, float px,
    afterhours::colors::FontWeight weight =
        afterhours::colors::FontWeight::Regular) {
    return s == nullptr ? 0.0f
                        : text_px_mono(std::string_view(s), px, weight);
}

// The one shared corner radius for chat surfaces (user prompt bubble + tool
// card) so they always match -- the owner: "corners of my prompt must match the tool
// call". A pixel value, handed straight to with_corner_radius.
//
// This used to need a roundness_for_px() helper, because with_roundness takes a
// FRACTION of the short side: the same fraction gives a different corner on a
// 28px tool row than on a tall bubble, so matching them meant computing a
// fraction per element from its own dimensions -- dimensions the caller had to
// know, and sometimes guessed (one site passed `bodyH + 17.0f`). afterhours
// takes pixels directly now and resolves against the real rect, so the helper
// and the guessing are gone.
constexpr float kChatCorner = radius::kBubble;

}  // namespace theme

// Layout constants referenced by the design-system presets.
namespace theme {
namespace layout {

// Rounded corners (all four).
inline const std::bitset<4> ROUNDED_CORNERS = std::bitset<4>(0b1111);

// Roundness (0.0 = square, 1.0 = pill).
constexpr float ROUNDNESS_BUTTON = 0.4f;
constexpr float ROUNDNESS_BADGE = 0.6f;
constexpr float ROUNDNESS_BOX = 0.3f;

// Row sizing.
constexpr int FILE_ROW_HEIGHT = 26;

}  // namespace layout
}  // namespace theme
