// One replacement glyph per emoji cluster in text; one picture per
// cluster in a chrome title.
//
// The text stack has no colour-glyph table and no RGBA atlas
// (afterhours_gaps.md #627), so an emoji a person typed measures and
// draws as U+FFFD. What the app can hold it to is the count: a family is
// seven codepoints and one thing, and a row of seven diamonds would be
// a second defect on top of the missing picture. The library's
// visible_text does the folding; this pins it against the sequences a
// transcript actually carries, through the same call drawable_text
// makes, and checks a preview doesn't break a sequence before it gets
// there. The second half holds ui/emoji_clusters.h, which finds the
// clusters a sidebar row, tab or header draws as the platform's own
// colour pictures through ui/title_emoji.h, and prices them so a
// title ellipsizes where its pictures actually end.
//
// Coverage here is a stand-in -- Latin and the replacement itself -- so
// the test says what the folding does rather than what this machine's
// faces happen to hold. Whether a loaded face may claim emoji at all is
// test_script_fallback_fonts.cpp, and it may not: a cmap entry with no
// outline behind it turns a diamond into blank space.

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <afterhours/src/font_coverage.h>

#include "../../src/ecs/plain_preview.h"
#include "../../src/ui/emoji_clusters.h"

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

    // Chrome titles split on the same clusters the folding above
    // counts, because a family is one picture however many
    // codepoints wrote it. Flags pair up, skin tones and variation
    // selectors ride their base, and a keycap's digit joins its key.
    const auto found = [](const std::string& text) {
        std::vector<std::string> out;
        for (const auto cluster : hanabi::emoji::clusters(text))
            out.push_back(text.substr(cluster.begin,
                                      cluster.end - cluster.begin));
        return out;
    };
    CHECK(found("🤖 Cold Transmission") ==
          std::vector<std::string>{"🤖"});
    CHECK(found("🤖 animated podcast 🤖") ==
          (std::vector<std::string>{"🤖", "🤖"}));
    CHECK(found("👨‍👩‍👧‍👦 and 🇨🇦🇺🇸 and 👍🏽") ==
          (std::vector<std::string>{"👨‍👩‍👧‍👦", "🇨🇦", "🇺🇸", "👍🏽"}));
    CHECK(found("👩🏽‍💻 🏳️‍🌈 ❤️ 1️⃣ 🏴󠁧󠁢󠁥󠁮󠁧󠁿") ==
          (std::vector<std::string>{"👩🏽‍💻", "🏳️‍🌈", "❤️", "1️⃣",
                                    "🏴󠁧󠁢󠁥󠁮󠁧󠁿"}));
    // Text symbols keep the title's face and ink. A variation
    // selector is the one thing that changes that answer, because
    // it's the title asking for the picture by name.
    CHECK(found("★ ⌘ © ☀ → ✓").empty());
    CHECK(found("©️ ☀️") == (std::vector<std::string>{"©️", "☀️"}));
    CHECK(found("⌚ ⭐") == (std::vector<std::string>{"⌚", "⭐"}));
    CHECK(found("plain words, no pictures").empty());
    // A broken byte can't swallow the emoji after it.
    CHECK(found(std::string("\xff", 1) + "🤖") ==
          std::vector<std::string>{"🤖"});

    // Pricing, under a ruler the test controls: ten points a plain
    // codepoint, twenty for the one-em box at this font size. The
    // ellipsizer has to spend the box, not the replacement mark the
    // text ruler would have known about.
    const auto ruler = [](std::string_view text) {
        float total = 0.0f;
        for (const unsigned char c : text)
            if ((c & 0xC0) != 0x80) total += 10.0f;
        return total;
    };
    CHECK(hanabi::emoji::advance("a🤖b", 20.0f, ruler) == 40.0f);
    CHECK(hanabi::emoji::advance("plain", 20.0f, ruler) == 50.0f);
    const auto c_ruler = [&](const char* text) { return ruler(text); };
    CHECK(hanabi::emoji::fit("🤖 Cold Transmission", 70.0f, 20.0f,
                             c_ruler) == "🤖 Col…");
    CHECK(hanabi::emoji::fit("🤖 Cold", 200.0f, 20.0f, c_ruler) ==
          "🤖 Cold");
    // Half a family measures as the same box the whole one does, so
    // a cut inside the sequence has to come back whole.
    CHECK(hanabi::emoji::fit("ab👨‍👩‍👧‍👦cd", 50.0f, 20.0f, c_ruler) ==
          "ab👨‍👩‍👧‍👦…");
    CHECK(hanabi::emoji::fit("abcd🤖ef", 50.0f, 20.0f, c_ruler) ==
          "abcd…");

    if (g_failures == 0) {
        std::printf("ALL EMOJI CLUSTER TESTS PASSED\n");
        return 0;
    }
    std::printf("%d EMOJI CLUSTER TEST(S) FAILED\n", g_failures);
    return 1;
}
