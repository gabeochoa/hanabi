// The design-token foundation, checked where it's defined.
//
// The reference's numbers are mostly formulas, so this file pins the resolved
// bytes for both defaults rather than restating the formulas. A composite that
// rounds its alpha to a byte first, mixes in sRGB where the platform mixes in
// Generic RGB, or drops one of the grounds a correction checks will land a
// channel or more away and fail here by name.
#include <cmath>
#include <cstdio>

#include "../../src/ui/control_state.h"
#include "../../src/ui/theme.h"

static int failures = 0;

static void expect(const char* name, theme::Color got, unsigned r, unsigned g,
                   unsigned b) {
    if (got.r != r || got.g != g || got.b != b) {
        std::printf("FAIL %s: got #%02X%02X%02X want #%02X%02X%02X\n", name,
                    got.r, got.g, got.b, r, g, b);
        ++failures;
    }
}

static void check(const char* name, bool ok) {
    if (!ok) {
        std::printf("FAIL %s\n", name);
        ++failures;
    }
}

static void use(theme::Mode mode) {
    theme::set_accent_choice(theme::kDefaultChoice);
    theme::set_highlight_choice(theme::kDefaultChoice);
    theme::set_look(mode, theme::Palette::Default);
}

// Flat composites over canvas and surface, both defaults. Exact opacities
// matter here: 6% stored as 15/255 puts the light sidebar hover a channel out.
static void test_composites() {
    use(theme::Mode::Dark);
    const theme::Color c = theme::panel_bg(), s = theme::sidebar_bg();
    expect("dark hairline canvas", theme::hairline_on(c), 0x26, 0x2F, 0x38);
    expect("dark hairline surface", theme::hairline_on(s), 0x2E, 0x38, 0x43);
    expect("dark tertiary canvas", theme::tertiary_on(c), 0x6B, 0x79, 0x83);
    expect("dark row hover canvas", theme::row_hover_on(c), 0x1B, 0x22, 0x2A);
    expect("dark row hover surface", theme::row_hover_on(s), 0x24, 0x2C, 0x37);
    expect("dark button hover canvas", theme::button_hover_on(c), 0x2E, 0x34, 0x3C);
    expect("dark button hover surface", theme::button_hover_on(s), 0x36, 0x3E, 0x47);
    expect("dark button press canvas", theme::button_press_on(c), 0x5C, 0x61, 0x68);
    expect("dark selected canvas", theme::selected_on(c), 0x19, 0x37, 0x4D);
    expect("dark selected surface", theme::selected_on(s), 0x20, 0x3F, 0x56);
    expect("dark queued card", theme::queued_card_on(c), 0x13, 0x25, 0x34);
    expect("dark well canvas", theme::well_on(c), 0x0A, 0x10, 0x17);
    expect("dark well surface", theme::well_on(s), 0x12, 0x18, 0x21);
    expect("dark scrim canvas", theme::scrim_on(c), 0x08, 0x0D, 0x13);
    expect("dark field border", theme::field_border_on(c), 0x33, 0x3C, 0x46);
    expect("dark segment selected", theme::segment_selected_on(c), 0x1D, 0x44, 0x5F);
    expect("dark segment border", theme::segment_border_on(c), 0x2D, 0x75, 0xA2);
    expect("dark row card", theme::transcript_row_card_on(c), 0x13, 0x1B, 0x25);
    expect("dark dock focus wash", theme::dock_focus_wash_on(c), 0x10, 0x1C, 0x28);
    expect("dark catalog plain selected",
           theme::catalog_plain_wash_on(c, 0.0, true), 0x48, 0x4D, 0x55);
    expect("dark catalog plain destructive",
           theme::catalog_plain_wash_on(c, 0.0, true, true), 0x46, 0x23, 0x2B);

    expect("dark accent fill", theme::accent_fill(), 0x1F, 0x6F, 0xA8);
    expect("dark danger fill", theme::danger_fill(), 0xC7, 0x2B, 0x31);
    expect("dark highlight fill", theme::highlight_fill(), 0x85, 0x67, 0xB1);
    expect("dark switch knob is black", theme::switch_off_knob(), 0, 0, 0);
    expect("dark chip ink", theme::chip_on_ink(), 0x3F, 0xA0, 0xDC);
    expect("dark primary hover", theme::primary_hover(), 0x35, 0x7D, 0xB1);
    expect("dark primary press", theme::primary_press(), 0x18, 0x57, 0x83);
    expect("dark round disabled", theme::round_icon_disabled_on(c), 0x30, 0x3A, 0x43);
    expect("dark round disabled glyph",
           theme::round_icon_disabled_glyph_on(theme::round_icon_disabled_on(c)),
           0x8D, 0x93, 0x98);
    expect("dark badge", theme::attention_badge(), 0xC3, 0x53, 0x04);

    use(theme::Mode::Light);
    const theme::Color lc = theme::panel_bg(), ls = theme::sidebar_bg();
    expect("light hairline canvas", theme::hairline_on(lc), 0xD7, 0xDC, 0xE0);
    expect("light hairline surface", theme::hairline_on(ls), 0xDE, 0xE1, 0xE2);
    expect("light row hover canvas", theme::row_hover_on(lc), 0xE9, 0xEB, 0xEE);
    expect("light row hover surface", theme::row_hover_on(ls), 0xF1, 0xF1, 0xF1);
    expect("light button hover equals row", theme::button_hover_on(lc), 0xE9, 0xEB, 0xEE);
    expect("light button press", theme::button_press_on(lc), 0xD6, 0xD8, 0xDB);
    expect("light selected canvas", theme::selected_on(lc), 0xBC, 0xD2, 0xE0);
    expect("light selected surface", theme::selected_on(ls), 0xC2, 0xD6, 0xE2);
    expect("light well canvas", theme::well_on(lc), 0xC1, 0xC2, 0xC5);
    expect("light scrim canvas", theme::scrim_on(lc), 0xC6, 0xC7, 0xCA);
    expect("light link", theme::link(), 0x0D, 0x43, 0x62);
    expect("light switch knob is white", theme::switch_off_knob(), 255, 255, 255);
    expect("light code", theme::code_bg(), 0xE6, 0xE7, 0xE8);
}

// Rows, catalog rows, and catalog plain buttons select three different ways,
// and a chosen accent has to move the code derivation along with selection.
static void test_rules_not_hexes() {
    use(theme::Mode::Dark);
    const theme::Color ground = theme::sidebar_bg();
    hanabi::control::State selected;
    selected.selected = true;
    hanabi::control::State selected_hover = selected;
    selected_hover.hovered = true;
    check("row hover never stacks on selection",
          hanabi::control::row_fill(selected_hover, ground).r ==
              hanabi::control::row_fill(selected, ground).r);
    check("catalog row wash does stack",
          hanabi::control::fill(selected_hover, ground).r !=
              hanabi::control::fill(selected, ground).r);
    hanabi::control::State pressed = selected;
    pressed.pressed = true;
    check("catalog plain press outranks its floor",
          hanabi::control::plain_button_fill(pressed, ground).r !=
              hanabi::control::plain_button_fill(selected, ground).r);
    check("hit floor is 24, comfortable is 28",
          hanabi::control::kMinHitTarget == 24.0f &&
              hanabi::control::kComfortableHitTarget == 28.0f &&
              hanabi::control::meets_hit_target(24.0f, 24.0f));

    const theme::Color keyword = theme::syntax_keyword();
    theme::set_accent_choice(theme::kAccentSwatches[1].key);
    check("code hues rotate with a chosen accent",
          theme::syntax_keyword().r != keyword.r ||
              theme::syntax_keyword().g != keyword.g ||
              theme::syntax_keyword().b != keyword.b);
    use(theme::Mode::Dark);

    // A light pane inside a dark window: the strip follows the pane, the bed
    // stays with the app theme.
    {
        theme::PaneScope pane(theme::Mode::Light, theme::kDefaultChoice);
        expect("pane bar is light",
               theme::color::to_color(theme::shell().bar), 0xE9, 0xEB, 0xEE);
        expect("bed stays dark", theme::chrome::bed(), 0x05, 0x08, 0x0D);
    }

    // Backdrop legibility resolves rather than reading a band table.
    const theme::GroundOpacities dark = theme::grounds();
    check("dark bubbles 0.60", std::abs(dark.user_bubble - 0.60) < 1e-9 &&
                                   std::abs(dark.agent_bubble - 0.60) < 1e-9);
    check("dark sidebar/settings 0.88",
          std::abs(dark.sidebar - 0.88) < 1e-9 &&
              std::abs(dark.settings - 0.88) < 1e-9);
    check("dark strip 0.88, dock 0.82",
          std::abs(dark.composer_strip - 0.88) < 1e-9 &&
              std::abs(dark.composer_dock - 0.82) < 1e-9);
    use(theme::Mode::Light);
    const theme::GroundOpacities light = theme::grounds();
    check("light bubbles 0.60", std::abs(light.user_bubble - 0.60) < 1e-9);
    check("light strip 0.82, dock at its 0.80 ceiling",
          std::abs(light.composer_strip - 0.82) < 1e-9 &&
              std::abs(light.composer_dock - 0.80) < 1e-9);
    use(theme::Mode::Dark);
}

static void test_type_and_geometry() {
    using namespace theme;
    check("four chrome steps", type_scale::kCaption == 10.0f &&
                                   type_scale::kBody == 12.0f &&
                                   type_scale::kTitle == 16.0f &&
                                   type_scale::kLargeTitle == 20.0f);
    check("transcript sits outside the ramp",
          type_scale::transcript::kBody == 13.0f &&
              type_scale::transcript::kHeading[3] == 13.0f &&
              type_scale::transcript::kTableHeader == 12.0f &&
              type_scale::transcript::kTableBody == 13.0f);
    check("strip exceptions", type_scale::kStripLabel == 11.0f &&
                                  type_scale::kToggleChipLabel == 10.0f &&
                                  type_scale::kMiniTabTitle == 11.5f);
    check("legacy aliases land on the ramp",
          type::SM_PT == 12.0f && type::ROW_PT == 12.0f &&
              type::MICRO_PT == 10.0f && type::LG_PT == 16.0f &&
              type::BODY_PT == 13.0f);
    check("brand row starts 76pt inside the card",
          geometry::window::kBrandLeadingInCard == 76.0f &&
              geometry::window::kInset == 8.0f &&
              radius::kWindowFrame == 13.0f);
    check("dock rests at 70", geometry::composer::kDockRestingHeight == 70.0f);
    check("card chrome is 10, not 12", radius::kCardChrome == 10.0f &&
                                           radius::kCard == 12.0f);
    check("concentric radius floors at the inner corner",
          radius::concentric(10.0f, 4.0f) == 6.0f &&
              radius::concentric(6.0f, 4.0f) >= radius::kInner);
}

int main() {
    test_composites();
    test_rules_not_hexes();
    test_type_and_geometry();
    if (failures == 0) std::puts("design tokens: PASS");
    return failures == 0 ? 0 : 1;
}
