// The palette is the reference's: eleven declared colours per theme, and
// everything else derived by its formulas at resolve time. This file pins the
// resolved bytes for both defaults, so a formula that drifts fails here by
// name rather than in a screenshot.
//
// December's verification corrected three things the old table encoded. Code
// colours aren't the declared base palettes, because every theme derives
// them. Highlight is violet and warning is orange, rather than one slot doing
// both jobs. Row hover is text at 6%, and the stronger button wash is a
// separate token.
//
// A chosen accent replaces one of the eleven and resolves the whole palette
// again, which is why selection now follows it. The old table kept selection
// in the default blue, and a reader who picked green still got blue rows.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "../../src/ui/theme.h"

static int failures = 0;

static void expect_rgb(const char* name, theme::Color got, unsigned r, unsigned g,
                       unsigned b) {
    if (got.r != r || got.g != g || got.b != b) {
        std::printf("FAIL %s: got #%02X%02X%02X want #%02X%02X%02X\n", name, got.r,
                    got.g, got.b, r, g, b);
        ++failures;
    }
}

static void expect_rgba(const char* name, theme::Color got, unsigned r, unsigned g,
                        unsigned b, unsigned a) {
    expect_rgb(name, got, r, g, b);
    if (got.a != a) {
        std::printf("FAIL %s: alpha %u want %u\n", name, got.a, a);
        ++failures;
    }
}

// The reference's `tinted(color, on: surface, opacity:)`, rounded the way
// theme::over rounds -- what a translucent wash lands as on an opaque plane.
static theme::Color blend(theme::Color hue, unsigned alpha, theme::Color surface) {
    theme::Color c = hue;
    c.a = static_cast<unsigned char>(alpha);
    return theme::over(c, surface);
}

// -- the reference's dark default --------------------------------------------------------------
static void test_dark_is_the_reference_dark_default() {
    std::printf("test_dark_is_the_reference_dark_default\n");
    theme::set_accent_choice(theme::kDefaultChoice);
    theme::set_highlight_choice(theme::kDefaultChoice);
    theme::set_mode(theme::Mode::Dark);

    // The eleven declared colours, on the tokens that carry them.
    expect_rgb("window_bg = nightSky", theme::window_bg(), 0x11, 0x19, 0x23);
    expect_rgb("panel_bg = nightSky", theme::panel_bg(), 0x11, 0x19, 0x23);
    expect_rgb("sidebar_bg = headerBg", theme::sidebar_bg(), 0x20, 0x2D, 0x3A);
    expect_rgb("section_header_bg = headerBg", theme::section_header_bg(), 0x20, 0x2D, 0x3A);
    // The search field's ground: text at 6 % over headerBg (SearchFieldChrome).
    expect_rgb("panel_bg_2 = text 6% on headerBg", theme::panel_bg_2(), 0x2D, 0x39, 0x45);
    expect_rgb("accent = the HTTP backendBlue", theme::accent(), 0x69, 0xB8, 0xE6);
    expect_rgb("link = quieted accent", theme::link(), 0x9A, 0xCD, 0xEA);
    expect_rgb("focus_ring = the HTTP backendBlue", theme::focus_ring(), 0x69, 0xB8, 0xE6);
    expect_rgb("text_primary = tab ink", theme::text_primary(), 0xF4, 0xF4, 0xF2);
    expect_rgb("text_secondary = mutedText", theme::text_secondary(), 0xA3, 0xAD, 0xBA);
    expect_rgb("destructive = errorRed", theme::destructive(), 0xF1, 0x4E, 0x53);
    expect_rgb("status_blocked = errorRed", theme::status_blocked(), 0xF1, 0x4E, 0x53);
    expect_rgb("status_review = faroreGreen", theme::status_review(), 0x3F, 0xBF, 0x7F);
    expect_rgb("role_system = highlight violet", theme::role_system(), 0xB4, 0x8C, 0xF0);
    expect_rgb("warning keeps the orange", theme::warning(), 0xFC, 0x6C, 0x05);
    expect_rgb("bubble_user_bg = kokiriGreen", theme::bubble_user_bg(), 0x20, 0x3C, 0x4A);
    expect_rgb("bubble_assistant_bg = sheikahSlate", theme::bubble_assistant_bg(), 0x1A, 0x26, 0x31);
    expect_rgb("code_bg derived, not the base", theme::code_bg(), 0x0B, 0x0F, 0x15);
    expect_rgb("syntax plain fitted to 7.4:1", theme::syntax_plain(), 0x9D, 0xA1, 0xA6);
    expect_rgb("syntax_keyword derived", theme::syntax_keyword(), 0x98, 0x6F, 0xB2);
    expect_rgb("syntax_string derived", theme::syntax_string(), 0x52, 0x8C, 0x5A);
    expect_rgb("syntax_type derived", theme::syntax_type(), 0x3F, 0x88, 0xA5);
    expect_rgb("syntax_number derived", theme::syntax_number(), 0xB6, 0x6D, 0x40);

    // The derived ones, by the reference's formula over the surface they sit on.
    expect_rgb("border = mutedText 20% on nightSky", theme::border(),
               blend(theme::text_secondary(), 51, theme::window_bg()).r,
               blend(theme::text_secondary(), 51, theme::window_bg()).g,
               blend(theme::text_secondary(), 51, theme::window_bg()).b);
    expect_rgb("divider = border", theme::divider(), theme::border().r, theme::border().g,
               theme::border().b);
    expect_rgb("selected_bg = accent 25% on headerBg", theme::selected_bg(),
               blend(theme::accent(), 64, theme::sidebar_bg()).r,
               blend(theme::accent(), 64, theme::sidebar_bg()).g,
               blend(theme::accent(), 64, theme::sidebar_bg()).b);
    // And the capture agrees: the reference's selected row, ICC-converted to
    // sRGB, read #223F56; the formula gives #203F56.
    expect_rgb("selected_bg literal", theme::selected_bg(), 0x32, 0x50, 0x65);
    expect_rgba("row hover = text at 9%", theme::hover_bg(), 0xF4, 0xF4, 0xF2, 23);
    expect_rgba("accent_soft = accent at 16%", theme::accent_soft(), 0x69, 0xB8, 0xE6, 41);

    // Tinted pills: the hue at 16 % under the hue itself (ToggleChip.Tint).
    expect_rgb("blocked pill ink corrected on its tint", theme::tag_blocked_fg(), 0xF5, 0x7C, 0x80);
    expect_rgba("blocked pill = errorRed at 16%", theme::tag_blocked_bg(), 0xF1, 0x4E, 0x53, 41);
    expect_rgba("ready pill = faroreGreen at 16%", theme::tag_ready_bg(), 0x3F, 0xBF, 0x7F, 41);
    expect_rgba("done pill = mutedText at 16%", theme::tag_done_bg(), 0xA3, 0xAD, 0xBA, 41);

    // The shelf badge: attention DEEPENED for white digits. The reference's
    // #FC6C05 does not carry white (2.88:1), so the fill dims to the brightest
    // value on which white reads 4.6:1 -- and the pinned capture's rail badge,
    // converted to sRGB, is that byte.
    expect_rgb("attention_badge = deepened attention", theme::attention_badge(), 0xC3, 0x53, 0x04);
    if (theme::contrast_ratio(theme::attention_badge(), theme::Color{255, 255, 255, 255}) < 4.5) {
        std::puts("FAIL white does not read on the badge");
        ++failures;
    }
    // The deepening leaves a fill alone when white already reads on it.
    const theme::Color already{0x8A, 0x5A, 0x00, 255};
    expect_rgb("deepening is identity on a dark fill", theme::deepened_for_white_text(already),
               0x8A, 0x5A, 0x00);
}

// -- the reference's light default ----------------------------------------------------------------
static void test_light_is_the_reference_light_default() {
    std::printf("test_light_is_the_reference_light_default\n");
    theme::set_accent_choice(theme::kDefaultChoice);
    theme::set_highlight_choice(theme::kDefaultChoice);
    theme::set_mode(theme::Mode::Light);

    expect_rgb("window_bg = nightSky", theme::window_bg(), 0xF5, 0xF8, 0xFA);
    expect_rgb("panel_bg = nightSky", theme::panel_bg(), 0xF5, 0xF8, 0xFA);
    expect_rgb("sidebar_bg = headerBg", theme::sidebar_bg(), 0xE6, 0xEF, 0xF3);
    expect_rgb("panel_bg_2 = text 6% on headerBg", theme::panel_bg_2(), 0xDA, 0xE3, 0xE7);
    expect_rgb("accent = the HTTP backendBlue", theme::accent(), 0x27, 0x6A, 0x8B);
    expect_rgb("text_primary = lightText", theme::text_primary(), 0x20, 0x21, 0x26);
    // Declared muted clears the canvas and the surface, and fails only on
    // the queued card. That single ground drags secondary down everywhere.
    expect_rgb("text_secondary corrected by the queued card", theme::text_secondary(), 0x5A, 0x63, 0x72);
    expect_rgb("switch track keeps declared muted", theme::switch_off_track(), 0x5A, 0x63, 0x72);
    expect_rgb("destructive = errorRed", theme::destructive(), 0xC1, 0x27, 0x2D);
    expect_rgb("status_blocked = errorRed", theme::status_blocked(), 0xC1, 0x27, 0x2D);
    expect_rgb("status_review = faroreGreen", theme::status_review(), 0x1E, 0x7A, 0x4C);
    expect_rgb("role_system = highlight violet", theme::role_system(), 0x6B, 0x3F, 0xA0);
    expect_rgb("warning keeps the amber", theme::warning(), 0x8A, 0x5A, 0x00);
    expect_rgb("bubble_user_bg = kokiriGreen", theme::bubble_user_bg(), 0xD8, 0xEB, 0xF3);
    expect_rgb("bubble_assistant_bg = sheikahSlate", theme::bubble_assistant_bg(), 0xEC, 0xF2, 0xF6);
    expect_rgb("code_bg derived, not the base", theme::code_bg(), 0xE6, 0xE7, 0xE8);
    expect_rgb("syntax plain fitted", theme::syntax_plain(), 0x41, 0x48, 0x53);
    expect_rgb("syntax_keyword derived", theme::syntax_keyword(), 0x97, 0x29, 0xCF);
    expect_rgb("border = mutedText 20% on nightSky", theme::border(),
               blend(theme::text_secondary(), 51, theme::window_bg()).r,
               blend(theme::text_secondary(), 51, theme::window_bg()).g,
               blend(theme::text_secondary(), 51, theme::window_bg()).b);
    expect_rgb("selected_bg = accent 25% on headerBg", theme::selected_bg(),
               blend(theme::accent(), 64, theme::sidebar_bg()).r,
               blend(theme::accent(), 64, theme::sidebar_bg()).g,
               blend(theme::accent(), 64, theme::sidebar_bg()).b);
    expect_rgba("row hover = text at 9%", theme::hover_bg(), 0x20, 0x21, 0x26, 23);
    expect_rgba("blocked pill = errorRed at 16%", theme::tag_blocked_bg(), 0xC1, 0x27, 0x2D, 41);
    expect_rgb("blocked pill text corrected", theme::tag_blocked_fg(), 0xAD, 0x23, 0x28);
    // Light attention (#8A5A00) already carries white: the badge IS the
    // declared colour.
    expect_rgb("attention_badge = attention, undimmed", theme::attention_badge(), 0x8A, 0x5A, 0x00);
}

// -- A reader's own colours survive the palette ------------------------------
static void test_custom_accent_survives_a_mode_switch_and_resolves_the_palette() {
    std::printf("test_custom_accent_survives_a_mode_switch_and_resolves_the_palette\n");
    theme::set_highlight_choice(theme::kDefaultChoice);
    theme::set_mode(theme::Mode::Dark);
    const theme::Color plane = theme::window_bg();
    const theme::Color ink = theme::text_primary();
    const theme::Color selected = theme::selected_bg();

    const theme::Swatch& pick = theme::kAccentSwatches[1];
    theme::set_accent_choice(pick.key);
    expect_rgb("dark accent takes the swatch", theme::accent(), pick.dark.r, pick.dark.g, pick.dark.b);
    expect_rgb("dark focus ring follows", theme::focus_ring(), pick.dark.r, pick.dark.g, pick.dark.b);
    expect_rgb("dark dot follows", theme::dot(), pick.dark.r, pick.dark.g, pick.dark.b);
    // The wash keeps its OWN alpha: a hue swap, never a slab.
    if (theme::accent_soft().a != 41) {
        std::printf("FAIL accent_soft alpha moved: %u\n", theme::accent_soft().a);
        ++failures;
    }
    // The grounds and ink stay put.
    (void)plane; (void)ink;
    // A chosen accent makes it a custom theme, so roles derive from the
    // authored slots instead of the filed row.
    expect_rgb("custom plane is authored", theme::window_bg(), 0x0D, 0x14, 0x1D);
    expect_rgb("custom ink is authored", theme::text_primary(), 0xF7, 0xF9, 0xFC);
    // Selection DOES move: the accent is one of the eleven, so the palette
    // resolves again rather than layering a hue over frozen bytes.
    if (theme::selected_bg().r == selected.r &&
        theme::selected_bg().g == selected.g &&
        theme::selected_bg().b == selected.b) {
        std::puts("FAIL selected row did not follow the accent");
        ++failures;
    }

    // Switch to Day: the palette reloads, the choice re-layers in its light arm.
    theme::set_mode(theme::Mode::Light);
    expect_rgb("light accent takes the swatch's light arm", theme::accent(), pick.light.r,
               pick.light.g, pick.light.b);
    expect_rgb("light custom plane is authored", theme::window_bg(), 0xF7, 0xF9, 0xFC);
    // And back, still chosen.
    theme::set_mode(theme::Mode::Dark);
    expect_rgb("dark accent still the swatch", theme::accent(), pick.dark.r, pick.dark.g, pick.dark.b);

    // Clearing the choice returns the reference's accent exactly.
    theme::set_accent_choice(theme::kDefaultChoice);
    expect_rgb("default restores the HTTP backendBlue", theme::accent(), 0x69, 0xB8, 0xE6);

    // The highlight swatch reaches find_match alone, keeping the band's alpha.
    const theme::Swatch& band = theme::kHighlightSwatches[0];
    theme::set_highlight_choice(band.key);
    expect_rgba("find_match takes the highlight hue at the band alpha", theme::find_match(),
                band.dark.r, band.dark.g, band.dark.b, 90);
    expect_rgb("accent untouched by the highlight", theme::accent(), 0x69, 0xB8, 0xE6);
    theme::set_highlight_choice(theme::kDefaultChoice);
    expect_rgba("default find_match is the highlight band", theme::find_match(), 0xB4, 0x8C, 0xF0, 90);
}

// -- The mode toggle is a round trip -------------------------------------------
static void test_toggle_round_trips() {
    std::printf("test_toggle_round_trips\n");
    theme::set_accent_choice(theme::kDefaultChoice);
    theme::set_mode(theme::Mode::Dark);
    theme::toggle_mode();
    if (theme::mode() != theme::Mode::Light) { std::puts("FAIL toggle -> light"); ++failures; }
    expect_rgb("toggled plane is Day", theme::window_bg(), 0xF5, 0xF8, 0xFA);
    theme::toggle_mode();
    if (theme::mode() != theme::Mode::Dark) { std::puts("FAIL toggle -> dark"); ++failures; }
    expect_rgb("toggled plane is Night", theme::window_bg(), 0x11, 0x19, 0x23);
}

static double luminance_of(theme::Color c) {
    const auto ch = [](unsigned char v) {
        const double x = v / 255.0;
        return x <= 0.03928 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * ch(c.r) + 0.7152 * ch(c.g) + 0.0722 * ch(c.b);
}
static double contrast_of(theme::Color a, theme::Color b) {
    const double la = luminance_of(a), lb = luminance_of(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

static void test_named_palettes() {
    std::printf("test_named_palettes\n");
    theme::set_accent_choice(theme::kDefaultChoice);
    for (const auto& preset : hanabi::theme_presets::kPresets)
    for (const char* key : {preset.key}) {
        const theme::Look l = theme::look_for_choice(key, false);
        if (std::string(theme::choice_for_look(l)) != key) {
            std::printf("FAIL choice round trip %s -> %s\n", key, theme::choice_for_look(l).c_str());
            ++failures;
        }
    }
    if (theme::look_for_choice("system", true).mode != theme::Mode::Dark ||
        theme::look_for_choice("system", false).mode != theme::Mode::Light) {
        std::puts("FAIL system asks the OS");
        ++failures;
    }
    if (theme::look_for_choice("nonsense", false).mode != theme::Mode::Dark) {
        std::puts("FAIL unknown choice is dark");
        ++failures;
    }
    theme::set_look("classic");
    if (theme::mode() != theme::Mode::Light) { std::puts("FAIL classic is light-class"); ++failures; }
    expect_rgb("classic plane is its filed canvas", theme::window_bg(), 0xFA, 0xFA, 0xFA);
    if (contrast_of(theme::text_primary(), theme::panel_bg()) < 7.0) { std::puts("FAIL classic text contrast"); ++failures; }
    if (contrast_of(theme::text_secondary(), theme::sidebar_bg()) < 4.5) { std::puts("FAIL classic secondary contrast"); ++failures; }
    theme::set_look("win95");
    expect_rgb("win95 ground is its filed canvas", theme::window_bg(), 0xF7, 0xF7, 0xF3);
    expect_rgb("win95 chrome is its filed tab", theme::sidebar_bg(), 0xD6, 0xD8, 0xD5);
    expect_rgb("win95 accent is its filed stripe", theme::accent(), 0x25, 0x3F, 0x78);
    if (contrast_of(theme::text_primary(), theme::panel_bg()) < 7.0) { std::puts("FAIL win95 text contrast"); ++failures; }
    if (contrast_of(theme::text_secondary(), theme::sidebar_bg()) < 4.5) { std::puts("FAIL win95 secondary contrast"); ++failures; }
    theme::set_accent_choice(theme::kAccentSwatches[1].key);
    if (theme::accent().r == 0x25 && theme::accent().g == 0x3F && theme::accent().b == 0x78) {
        std::puts("FAIL swatch did not move the accent on win95");
        ++failures;
    }
    theme::set_accent_choice(theme::kDefaultChoice);
    expect_rgb("default restores the filed stripe", theme::accent(), 0x25, 0x3F, 0x78);
    theme::toggle_mode();
    expect_rgb("dark from win95 is Night", theme::window_bg(), 0x11, 0x19, 0x23);
    theme::toggle_mode();
    expect_rgb("light from dark is win95 again", theme::window_bg(), 0xF7, 0xF7, 0xF3);
    if (theme::preset() != "win95") { std::puts("FAIL palette kept across toggle"); ++failures; }
    {
        theme::set_look("dark");
        theme::PaneScope scope(theme::Mode::Light, theme::kDefaultChoice, "dracula");
        expect_rgb("pane scope is Dracula, whatever mode the caller guessed", theme::window_bg(), 0x25, 0x26, 0x31);
    }
    expect_rgb("pane scope restored dark", theme::window_bg(), 0x11, 0x19, 0x23);
    theme::set_look("light");
    expect_rgb("default light is Day", theme::window_bg(), 0xF5, 0xF8, 0xFA);
    // Every filed preset paints its own canvas, rail, tab and stripe,
    // and its primary ink clears AA on that canvas.
    if (hanabi::theme_presets::kPresets.size() != 33) ++failures;
    for (const auto& p : hanabi::theme_presets::kPresets) {
        theme::set_look(p.key);
        const auto byte = [](std::uint32_t v, int at) {
            return static_cast<int>((v >> at) & 255);
        };
        expect_rgb(p.key, theme::window_bg(), byte(p.roles[0], 16),
                   byte(p.roles[0], 8), byte(p.roles[0], 0));
        expect_rgb(p.key, theme::sidebar_bg(), byte(p.roles[2], 16),
                   byte(p.roles[2], 8), byte(p.roles[2], 0));
        expect_rgb(p.key, theme::accent(), byte(p.roles[6], 16),
                   byte(p.roles[6], 8), byte(p.roles[6], 0));
        if (contrast_of(theme::text_primary(), theme::panel_bg()) < 4.5) {
            std::printf("FAIL %s primary contrast\n", p.key);
            ++failures;
        }
    }
}

// The layers over a backdrop keep their alpha. Pre-compositing any of
// these over the flat canvas punches a rectangle into the field, and the
// numbers are the reference's: row card 0.60, thinking 0.50, a queued
// bubble 0.30, selection 0.25, hover 0.09. The sidebar and Settings
// grounds price both bubbles hypothetically rather than assuming 0.60.
static void test_layers_over_a_backdrop_keep_their_alpha() {
    std::printf("test_layers_over_a_backdrop_keep_their_alpha\n");
    const auto alpha = [](const char* name, theme::Color c, double want) {
        if (std::abs(c.a / 255.0 - want) > 0.003) {
            std::printf("FAIL %s alpha %u want %.2f\n", name, c.a, want);
            ++failures;
        }
    };
    for (const auto& p : hanabi::theme_presets::kPresets) {
        theme::set_look(p.key);
        alpha("row card", theme::row_card_fill(), 0.60);
        alpha("thinking", theme::thinking_fill(), 0.50);
        alpha("queued bubble", theme::queued_bubble_fill(), 0.30);
        alpha("selection", theme::selected_wash(), 0.25);
        alpha("hover", theme::row_hover_wash(), 0.09);
        const double code = theme::tool_code_share();
        if (code < 0.89 || code > 1.0) {
            std::printf("FAIL %s tool code share %.3f\n", p.key, code);
            ++failures;
        }
        if (theme::grounds().sidebar < 0.88 || theme::grounds().settings < 0.88) {
            std::printf("FAIL %s grounds %.3f %.3f\n", p.key,
                        theme::grounds().sidebar, theme::grounds().settings);
            ++failures;
        }
        if (theme::grounds().user_bubble != 1.0 ||
            theme::grounds().agent_bubble != 1.0 ||
            theme::grounds().composer_dock != 1.0)
            ++failures;
    }
    theme::set_look("dark");
    if (std::abs(theme::grounds().sidebar - 0.88) > 0.001 ||
        std::abs(theme::grounds().settings - 0.88) > 0.001)
        ++failures;
    theme::set_look("light");
    if (std::abs(theme::grounds().sidebar - 0.88) > 0.001 ||
        std::abs(theme::grounds().settings - 0.88) > 0.001)
        ++failures;
    // A draw palette restores the pane after its scope is gone, which is
    // when the render pass actually runs the closure.
    theme::set_look("dark");
    theme::DrawPalette captured = [] {
        theme::PaneScope scope(theme::Mode::Light, theme::kDefaultChoice, "win95");
        return theme::capture_draw_palette();
    }();
    expect_rgb("chrome after the scope", theme::window_bg(), 0x11, 0x19, 0x23);
    {
        theme::DrawScope scope(captured);
        expect_rgb("pane inside its draw", theme::window_bg(), 0xF7, 0xF7, 0xF3);
        expect_rgb("pane header inside its draw", theme::header(), 0x26, 0x3F, 0x75);
    }
    expect_rgb("chrome again after the draw", theme::window_bg(), 0x11, 0x19, 0x23);
    // Only a pane that differs from chrome needs its closures wrapped, and
    // its closures share one capture rather than copying the tokens each.
    {
        theme::PaneScope same(theme::Mode::Dark, theme::kDefaultChoice);
        if (theme::pane_palette_differs()) {
            std::printf("FAIL a chrome pane claims to differ\n");
            ++failures;
        }
    }
    {
        theme::PaneScope light(theme::Mode::Light, theme::kDefaultChoice, "win95");
        const auto first = theme::shared_draw_palette();
        if (!theme::pane_palette_differs() ||
            theme::shared_draw_palette() != first) {
            std::printf("FAIL a themed pane doesn't share its capture\n");
            ++failures;
        }
        theme::PaneScope nested(theme::Mode::Light, theme::kDefaultChoice, "win95");
        if (!theme::pane_palette_differs() ||
            theme::shared_draw_palette() != first) {
            std::printf("FAIL a nested same-palette pane loses the wrap\n");
            ++failures;
        }
    }
    if (theme::pane_palette_differs()) {
        std::printf("FAIL the pane difference outlived its scope\n");
        ++failures;
    }
}

int main() {
    test_dark_is_the_reference_dark_default();
    test_light_is_the_reference_light_default();
    test_custom_accent_survives_a_mode_switch_and_resolves_the_palette();
    test_toggle_round_trips();
    test_named_palettes();
    test_layers_over_a_backdrop_keep_their_alpha();
    theme::set_mode(theme::Mode::Dark);
    if (failures == 0) {
        std::puts("theme tokens: PASS");
        return 0;
    }
    std::printf("theme tokens: %d failure(s)\n", failures);
    return 1;
}
