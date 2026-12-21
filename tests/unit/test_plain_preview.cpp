// A preview as one plain line (src/ecs/plain_preview.h).
//
// Home cards showed the agent's markdown verbatim -- `**Shipped** the
// [guide](https://…)` -- because digest::card_meta returned the preview
// and a plain label drew it, while the transcript parsed the same text
// properly. The boards, the palette and the mention picker had the same
// label and the same bug.
//
// The cases that matter most here aren't the markup ones. They're the
// ones that say ordinary previews don't move: the mock's state phrases
// have to survive byte for byte, because grouped cards read the
// separator out of them, and a preview that was nothing but markup has
// to come back empty so the card can fall back to its age.

#include <cstdio>
#include <string>

#include "../../src/ecs/digest_layout.h"
#include "../../src/ecs/plain_preview.h"
#include "../../src/ui/thread_mention.h"

static int g_failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);     \
            ++g_failures;                                               \
        }                                                               \
    } while (0)

static void same(const std::string& raw, const std::string& want) {
    const std::string& got = ecs::plain_preview(raw);
    if (got != want) {
        std::printf("  FAIL: [%s] -> [%s], wanted [%s]\n", raw.c_str(),
                    got.c_str(), want.c_str());
        ++g_failures;
    }
}

static void test_markup_becomes_words() {
    std::printf("-- markup becomes words\n");
    same("**Shipped** the [install guide](https://example.com/getting-"
         "started/installation-guide) \xe2\x80\x94 see `deploy_notes`",
         "Shipped the install guide \xe2\x80\x94 see deploy_notes");
    same("## Findings\nThree call sites re-parse the same payload.",
         "Findings Three call sites re-parse the same payload.");
    same("# Release readiness ##\n\n- first thing\n- [x] done thing\n"
         "1. numbered\n> quoted words\n---\n",
         "Release readiness first thing done thing numbered quoted words");
    same("```cpp\nint main() { return 0; }\n```\nafter the fence",
         "int main() { return 0; } after the fence");
    same("~~~text\ntilde fence\n~~~\ndone", "tilde fence done");
    same("| Check | Count |\n|:---|---:|\n| call sites | 3 |",
         "Check Count call sites 3");
    same("~~old plan~~ new plan, *emphasis* and _also_ and __strong__",
         "old plan new plan, emphasis and also and strong");
    same("![a screenshot](/tmp/shot.png) and [the file](src/ecs/x.h) and "
         "<https://example.com/docs>",
         "a screenshot and the file and https://example.com/docs");
    same("[guide]: https://example.com/guide\nsee the guide", "see the guide");
    same("Title\n===\nbody words", "Title body words");
    same("1) paren list\n12. twelve", "paren list twelve");
    // No placeholder box rides along with a bare address.
    const std::string& bare = ecs::plain_preview(
        "bare https://example.com/getting-started/installation-guide here");
    CHECK(bare ==
          "bare https://example.com/getting-started/installation-guide here");
    CHECK(bare.find("\xef\xbf\xbc") == std::string::npos);
}

static void test_ordinary_previews_do_not_move() {
    std::printf("-- ordinary previews do not move\n");
    // The mock's own shapes. Grouped cards strip the state phrase at the
    // separator, so these have to come back exactly as they went in.
    same("waiting on you \xc2\xb7 22m", "waiting on you \xc2\xb7 22m");
    same("self-running", "self-running");
    same("rebasing onto main", "rebasing onto main");
    // Markdown's near misses stay text.
    same("#42 is the follow-up ticket.", "#42 is the follow-up ticket.");
    same("2026. The year in review", "2026. The year in review");
    same("a * b and snake_case_name and 3 * 4 * 5",
         "a * b and snake_case_name and 3 * 4 * 5");
    same("[see above] (the second one)", "[see above] (the second one)");
    same("C++ and C# and a|b pipe", "C++ and C# and a|b pipe");
    same("key: someVeryLongIdentifier123 and cache_key=user_profile_v2",
         "key: someVeryLongIdentifier123 and cache_key=user_profile_v2");
    // Whitespace is the one thing that always moves, because a card has
    // one line to spend.
    same("   lots\n\n\nof   whitespace\t here  ", "lots of whitespace here");
    same("", "");
    same("```\n```", "");
    same("** **", "");
}

static void test_a_preview_is_redacted_like_a_message() {
    std::printf("-- a preview is redacted like a message\n");
    const std::string& r = ecs::plain_preview(
        "**Done**: password=hunter2hunter2, token_count=1234567890, "
        "[the file](https://e.com/f?sig=fakefake1234&page=2)");
    CHECK(r.find("hunter2hunter2") == std::string::npos);
    CHECK(r.find("fakefake1234") == std::string::npos);
    CHECK(r.find("token_count=1234567890") != std::string::npos);
    CHECK(r.find("the file") != std::string::npos);
    CHECK(r.find("**") == std::string::npos);
}

static void test_the_card_and_its_pitch_read_one_line() {
    std::printf("-- the card and its pitch read one line\n");
    std::string scratch;
    api::SessionSummary s;
    s.id = "p";
    s.title = "a thread";
    s.updated_at = static_cast<int64_t>(std::time(nullptr)) - 3600;
    s.preview = "**Shipped** the [guide](https://example.com/guide)";
    CHECK(ecs::digest::sub_line(s, false, scratch) == "Shipped the guide");
    CHECK(ecs::digest::sub_line(s, true, scratch) == "Shipped the guide");
    // Markup used to make a short preview long. The pitch reads the plain
    // line now, so a card whose words are sparse is a sparse card.
    s.preview = "**[22m](https://example.com/very/long/address/indeed)**";
    CHECK(ecs::digest::sub_line(s, false, scratch) == "22m");
    CHECK(ecs::digest::card_pitch(s, false, scratch) == 42.0f);
    // Nothing but markup falls back to the age rather than a blank line.
    s.preview = "```\n```";
    CHECK(ecs::digest::sub_line(s, true, scratch) == "1h");
    // A short Hebrew preview isn't an age, so it keeps the second line
    // where runs can order it.
    CHECK(!ecs::digest::sub_is_sparse("של"));
    CHECK(ecs::digest::sub_is_sparse("22m"));
    // The mock's grouped shape still splits at its separator.
    s.preview = "waiting on you \xc2\xb7 22m";
    CHECK(ecs::digest::sub_line(s, true, scratch) == "22m");
}

static void test_an_untitled_thread_offers_words() {
    std::printf("-- an untitled thread offers words\n");
    api::SessionSummary s;
    s.id = "u";
    s.preview = "## **Rebasing** the [stack](https://example.com/s)\nmore";
    CHECK(hanabi::mention::row_title(s) == "Rebasing the stack");
}

int main() {
    std::printf("=== plain preview tests ===\n");
    test_markup_becomes_words();
    test_ordinary_previews_do_not_move();
    test_a_preview_is_redacted_like_a_message();
    test_the_card_and_its_pitch_read_one_line();
    test_an_untitled_thread_offers_words();
    if (g_failures == 0) {
        std::printf("ALL PLAIN PREVIEW TESTS PASSED\n");
        return 0;
    }
    std::printf("%d PLAIN PREVIEW TEST(S) FAILED\n", g_failures);
    return 1;
}
