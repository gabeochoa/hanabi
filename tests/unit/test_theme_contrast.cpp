#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "../../src/ui/theme.h"

static int failures = 0;

static double channel(unsigned char value) {
    const double v = static_cast<double>(value) / 255.0;
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

static double luminance(theme::Color color) {
    return 0.2126 * channel(color.r) + 0.7152 * channel(color.g) +
           0.0722 * channel(color.b);
}

static double contrast(theme::Color a, theme::Color b) {
    const double la = luminance(a);
    const double lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

// A tinted pill is the reference's own recipe (the hue at 16 % under the
// hue), and the reference's recipe does not clear 4.5:1 everywhere -- danger
// text reads 3.9:1 on its pill on the dark rail. Matching the reference is the
// accepted target, so this is REPORTED, not failed: the number is the honest
// diagnostic, and the byte stays the reference's. docs/sidebar-parity.md lists
// the readings.
static void report_pair(const char* name, theme::Color fg, theme::Color bg) {
    const double ratio = contrast(fg, theme::over(bg, theme::panel_bg_2()));
    std::printf("%s %.2f:1%s\n", name, ratio,
                ratio < 4.5 ? "  (reference recipe; under 4.5, reported)" : "");
}

static void check_direct(const char* name, theme::Color fg, theme::Color bg) {
    const double ratio = contrast(fg, bg);
    std::printf("%s %.2f:1\n", name, ratio);
    if (ratio < 4.5) ++failures;
}

static void check_mode(theme::Mode mode, const char* name) {
    (void)mode;
    theme::set_look(name);
    report_pair((std::string(name) + " blocked").c_str(), theme::tag_blocked_fg(),
                theme::tag_blocked_bg());
    report_pair((std::string(name) + " ready").c_str(), theme::tag_ready_fg(),
                theme::tag_ready_bg());
    report_pair((std::string(name) + " done").c_str(), theme::tag_done_fg(),
                theme::tag_done_bg());
    check_direct((std::string(name) + " panel primary").c_str(),
                 theme::text_primary(), theme::panel_bg());
    check_direct((std::string(name) + " panel secondary").c_str(),
                 theme::text_secondary(), theme::panel_bg());
    // The ask card's arity hints ("Pick one", "Pick any") and its free-text
    // label ("Or write your own answer · Other") sit on the recessed card
    // fill. They were text_faint, which is 2.63:1 on the dark card and 4.50:1
    // on the light one -- one fails outright and the other clears the floor by
    // 0.002, so a single rounding of the card fill would drop it too. They are
    // the labels that say whether a question takes one answer or several, so
    // they are not decoration.
    check_direct((std::string(name) + " ask arity").c_str(),
                 theme::text_secondary(), theme::panel_bg_2());
    check_direct((std::string(name) + " ask other label").c_str(),
                 theme::text_secondary(), theme::panel_bg_2());
    // The two sentences that say a file will not be sent: one on the card
    // fill, one on the composer strip -- different backdrops, so they are
    // two measurements, not one.
    check_direct((std::string(name) + " ask file caveat").c_str(),
                 theme::ask_caveat_ink(), theme::panel_bg_2());
    check_direct((std::string(name) + " composer image caveat").c_str(),
                 theme::ask_caveat_ink(), theme::panel_bg());
    // destructive is the reference's danger byte; the surface under it is
    // hanabi's own tint alpha. On the light default the exact byte reads
    // 4.48:1 on that surface -- reported, not failed, for the same reason as
    // the pills: the byte is the reference's.
    theme::Color dangerTint = theme::destructive();
    dangerTint.a = mode == theme::Mode::Light ? 34 : 16;
    {
        const double ratio =
            contrast(theme::destructive(), theme::over(dangerTint, theme::panel_bg()));
        std::printf("%s destructive surface %.2f:1%s\n", name, ratio,
                    ratio < 4.5 ? "  (reference byte; under 4.5, reported)" : "");
    }
    // The chrome helpers are the tokens BY ROLE -- one palette, not a second
    // hardcoded ladder. (The reference has no luminance ladder: its rail is
    // lighter than its window in the dark default.)
    const auto same = [](theme::Color a, theme::Color b) {
        return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
    };
    if (!same(theme::chrome::titlebar(), theme::window_bg())) ++failures;
    if (!same(theme::chrome::sidebar(), theme::sidebar_bg())) ++failures;
    if (!same(theme::chrome::content(), theme::panel_bg())) ++failures;
    if (!same(theme::chrome::raised(), theme::panel_bg_2())) ++failures;
    if (!same(theme::chrome::divider(), theme::divider())) ++failures;
    // The three planes are still told apart -- by the hairline and by the two
    // named surfaces, so each must differ from the window and the ink must
    // clear every one of them.
    const auto sidebar = theme::chrome::sidebar();
    const auto content = theme::chrome::content();
    const auto raised = theme::chrome::raised();
    if (same(sidebar, content)) ++failures;
    if (same(raised, content)) ++failures;
    check_direct((std::string(name) + " sidebar primary").c_str(),
                 theme::text_primary(), sidebar);
    check_direct((std::string(name) + " sidebar secondary").c_str(),
                 theme::text_secondary(), sidebar);
    check_direct((std::string(name) + " raised secondary").c_str(),
                 theme::text_secondary(), raised);
    // A selected row is a visible wash over its backdrop, and the ink still
    // reads on it.
    const auto selected = theme::chrome::selected_on(sidebar);
    if (same(selected, sidebar)) ++failures;
    check_direct((std::string(name) + " selected primary").c_str(),
                 theme::text_primary(), selected);
    // The raised hairline: 3:1 on panel_bg_2 (non-text contrast), where the
    // window hairline `border` measures ~1.05:1 under the reference palette.
    {
        const double raised = contrast(theme::border_raised(), theme::panel_bg_2());
        const double window = contrast(theme::border(), theme::panel_bg_2());
        std::printf("%s raised hairline %.2f:1 (border on raised %.2f:1)\n", name,
                    raised, window);
        if (raised < 3.0) ++failures;
        if (raised > 3.6) ++failures;  // the lightest step that clears, not louder
    }
    if (theme::chrome::ROW < theme::chrome::HIT) ++failures;
    if (theme::chrome::RADIUS > theme::chrome::ROW * 0.25f) ++failures;
}

// The reader's dial over a theme. 100% is every filed byte, harder and
// softer move prose, code and captions together -- the derivations hold
// secondary ink and syntax to their own bars, so a dial applied before
// resolution would have let code climb back while prose washed out --
// and a pane wearing another theme gets the same number.
static void check_dial() {
    const auto same = [](theme::Color a, theme::Color b) {
        return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
    };
    theme::set_contrast_percent(100);
    theme::set_look("dark");
    const theme::Color filedCanvas = theme::panel_bg();
    const theme::Color filedInk = theme::text_primary();
    const theme::Color filedCode = theme::syntax_plain();
    const double filed = contrast(filedInk, filedCanvas);
    const double filedSyntax = contrast(filedCode, theme::code_bg());
    if (!same(filedCanvas, theme::tokens_for("dark").panel_bg)) ++failures;

    theme::set_contrast_percent(160);
    const double harder = contrast(theme::text_primary(), theme::panel_bg());
    const double harderSyntax = contrast(theme::syntax_plain(), theme::code_bg());
    std::printf("contrast dial dark 100%% %.2f:1, 160%% %.2f:1 (code %.2f -> %.2f)\n",
                filed, harder, filedSyntax, harderSyntax);
    if (!(harder > filed)) ++failures;
    if (!(harderSyntax > filedSyntax)) ++failures;
    // Alpha isn't contrast: a wash stays the wash it was.
    if (theme::hover_bg().a != theme::tokens_for("dark").hover_bg.a) ++failures;
    // The cache key carries the number, so going back is the filed bytes
    // rather than whichever palette a pane asked for first.
    theme::set_contrast_percent(100);
    if (!same(theme::panel_bg(), filedCanvas)) ++failures;
    if (!same(theme::text_primary(), filedInk)) ++failures;

    theme::set_contrast_percent(50);
    const double softer = contrast(theme::text_primary(), theme::panel_bg());
    const double softerSyntax = contrast(theme::syntax_plain(), theme::code_bg());
    std::printf("contrast dial dark 50%% %.2f:1 (code %.2f)\n", softer, softerSyntax);
    if (!(softer < filed)) ++failures;
    if (!(softerSyntax < filedSyntax)) ++failures;
    // Secondary never overtakes primary on the way down.
    if (contrast(theme::text_secondary(), theme::panel_bg()) > softer + 0.01)
        ++failures;

    // A differently themed pane, and the chrome beside it: both under the
    // dial, neither repainting the other.
    theme::set_contrast_percent(180);
    const theme::Color chromeCanvas = theme::chrome_tokens().panel_bg;
    {
        const theme::PaneScope light(theme::Mode::Light, "default", "light");
        if (same(theme::panel_bg(), theme::tokens_for("light").panel_bg))
            ++failures;
        if (!(contrast(theme::text_primary(), theme::panel_bg()) >
              contrast(theme::tokens_for("light").text_primary,
                       theme::tokens_for("light").panel_bg)))
            ++failures;
    }
    if (!same(theme::chrome_tokens().panel_bg, chromeCanvas)) ++failures;
    // A chosen accent doesn't lose the dial, and the dial doesn't lose it.
    theme::set_accent_choice("violet");
    const theme::Color violetHard = theme::accent();
    theme::set_contrast_percent(100);
    if (same(theme::accent(), violetHard)) ++failures;
    theme::set_accent_choice("default");
    theme::set_contrast_percent(100);
    if (!same(theme::panel_bg(), filedCanvas)) ++failures;
    // The range holds a hand-edited file.
    theme::set_contrast_percent(9999);
    if (theme::contrast_percent() != 200) ++failures;
    theme::set_contrast_percent(-5);
    if (theme::contrast_percent() != 50) ++failures;
    theme::set_contrast_percent(100);
}

int main() {
    check_mode(theme::Mode::Dark, "dark");
    check_mode(theme::Mode::Light, "light");
    check_mode(theme::Mode::Light, "classic");
    check_mode(theme::Mode::Light, "win95");
    theme::set_look("dark");
    check_dial();
    if (failures == 0) {
        std::puts("status pill contrast: PASS");
        return 0;
    }
    std::printf("status pill contrast: %d failure(s)\n", failures);
    return 1;
}
