// One replacement glyph per emoji cluster, while colour can't draw.
//
// The text stack has no colour-glyph table and no RGBA atlas
// (afterhours_gaps.md #627), so an emoji a person typed measures and
// draws as U+FFFD. What the app can hold it to is the count: a family is
// seven codepoints and one thing, and a row of seven diamonds would be
// a second defect on top of the missing picture. The library's
// visible_text does the folding; this pins it against the sequences a
// transcript actually carries, through the same call drawable_text
// makes, and checks a preview doesn't break a sequence before it gets
// there.
//
// Coverage here is a stand-in -- Latin and the replacement itself -- so
// the test says what the folding does rather than what this machine's
// faces happen to hold. Whether a loaded face may claim emoji at all is
// test_script_fallback_fonts.cpp, and it may not: a cmap entry with no
// outline behind it turns a diamond into blank space.

#include <cstdint>
#include <cstdio>
#include <string>

#include <afterhours/src/font_coverage.h>

#include "../../src/ecs/plain_preview.h"

static int g_failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);     \
            ++g_failures;                                               \
        }                                                               \
    } while (0)

static std::string drawn(const std::string& text) {
    const auto covered = [](std::uint32_t cp) {
        return cp < 0x2000 || cp == 0xFFFD;
    };
    std::string out;
    return afterhours::font_coverage::visible_text(text.c_str(), covered,
                                                   out)
               ? out
               : text;
}

static void same(const std::string& text, const std::string& want) {
    const std::string got = drawn(text);
    if (got != want) {
        std::printf("  FAIL: [%s] -> [%s], wanted [%s]\n", text.c_str(),
                    got.c_str(), want.c_str());
        ++g_failures;
    }
}

int main() {
    std::printf("=== emoji cluster tests ===\n");
    const std::string box = "\xef\xbf\xbd";
    same("a 😀 b", "a " + box + " b");
    // Joiners, skin tones, variation selectors and flag pairs fold into
    // the cluster they belong to.
    same("👨‍👩‍👧‍👦", box);
    same("👩🏽‍💻", box);
    same("🏳️‍🌈", box);
    same("👍🏽", box);
    same("❤️", box);
    same("🇨🇦", box);
    same("a👨‍👩‍👧‍👦b", "a" + box + "b");
    // Separate emoji stay separate, so the count a reader sees is the
    // count somebody sent.
    same("😀😀", box + box);
    same("🇨🇦🇺🇸", box + box);
    same("😀 👍🏽 🇨🇦", box + " " + box + " " + box);
    // A keycap's digit is text a face does hold, and it stays.
    same("1️⃣", "1");
    // Ordinary text doesn't come back changed at all.
    CHECK(drawn("rebasing onto main") == "rebasing onto main");

    // A preview keeps the sequence whole, so the folding above still
    // sees one cluster when the card draws it.
    const std::string& preview =
        ecs::plain_preview("**Family** 👨‍👩‍👧‍👦 and 🇨🇦 and 👍🏽");
    CHECK(preview == "Family 👨‍👩‍👧‍👦 and 🇨🇦 and 👍🏽");
    CHECK(drawn(preview) == "Family " + box + " and " + box + " and " + box);

    if (g_failures == 0) {
        std::printf("ALL EMOJI CLUSTER TESTS PASSED\n");
        return 0;
    }
    std::printf("%d EMOJI CLUSTER TEST(S) FAILED\n", g_failures);
    return 1;
}
