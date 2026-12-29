// Right-to-left order for one preview line (src/ecs/bidi_preview.h).
//
// The library reverses every word in a label holding any Arabic, so an
// English sentence with an Arabic phrase in it came back swapped end
// for end, and Hebrew got no ordering at all. These cases pin the
// app-side stand-in for one-line rows against UAX #9's answers for
// the shapes a row holds.
//
// Reading them: a run's text is what its LABEL gets. Arabic stays in
// logical order because the library shapes and reverses it, Hebrew
// arrives already reversed (the string in the test is the visual one,
// so copy it into an editor and it reads backwards), and Arabic-Indic
// digits go over backwards because the library flips any label holding
// an Arabic codepoint. The order of the runs is the visual order in
// every case, left to right.

#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ecs/bidi_preview.h"

static int g_failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);     \
            ++g_failures;                                               \
        }                                                               \
    } while (0)

using ecs::bidi::Kind;

// The runs as `kind:level:text` joined by a bar, so a failure prints
// the whole order instead of the first run that moved.
static std::string shape(const std::string& text,
                         ecs::bidi::Direction way = ecs::bidi::Direction::Auto) {
    std::string out;
    for (const auto& run : ecs::bidi::visual_runs(text, way)) {
        if (!out.empty()) out += "|";
        const char* kind = run.kind == Kind::Arabic       ? "ar"
                           : run.kind == Kind::Reversed   ? "he"
                           : run.kind == Kind::ArabicDigits ? "an"
                                                            : "ot";
        out += kind;
        out += std::to_string(run.level);
        out += ":";
        out += run.text;
    }
    return out;
}

static void same(const std::string& text, const std::string& want,
                 ecs::bidi::Direction way = ecs::bidi::Direction::Auto) {
    const std::string got = shape(text, way);
    if (got != want) {
        std::printf("  FAIL: [%s]\n    got  [%s]\n    want [%s]\n",
                    text.c_str(), got.c_str(), want.c_str());
        ++g_failures;
    }
}

static void test_english_keeps_its_label() {
    std::printf("-- english keeps its label\n");
    CHECK(!ecs::bidi::needs_bidi("rebasing onto main, 42 files"));
    CHECK(!ecs::bidi::needs_bidi("漢字 and 中文 and 한글"));
    CHECK(ecs::bidi::needs_bidi("Deploy مرحبا today"));
    CHECK(ecs::bidi::needs_bidi("Hello שלום today"));
    same("abc 123 def", "ot0:abc 123 def");
    same("", "");
}

static void test_mixed_sentences_order_both_ways() {
    std::printf("-- mixed sentences order both ways\n");
    // The reported defect: English around an Arabic phrase. The phrase
    // reverses inside itself and the English stays where it was.
    same("Deploy مرحبا بالعالم today",
         "ot0:Deploy |ar1:بالعالم|ot1: |ar1:مرحبا|ot0: today");
    // The same words under a right-to-left paragraph, where the Latin
    // word sits between the Arabic ones it separated.
    same("مرحبا بالعالم deploy اليوم",
         "ar1:اليوم|ot1: |ot2:deploy|ot1: |ar1:بالعالم|ot1: |ar1:مرحبا");
    // Hebrew, which the library doesn't order at all.
    same("Hello שלום עולם today",
         "ot0:Hello |he1:םלוע|ot1: |he1:םולש|ot0: today");
    same("שלום עולם deploy היום",
         "he1:םויה|ot1: |ot2:deploy|ot1: |he1:םלוע|ot1: |he1:םולש");
    // CJK is left-to-right text in this, not a neutral.
    same("漢字 مرحبا 中文", "ot0:漢字 |ar1:مرحبا|ot0: 中文");
}

static void test_numbers_read_forwards_and_sit_right() {
    std::printf("-- numbers read forwards and sit right\n");
    same("مرحبا 42 ملفا", "ar1:ملفا|ot1: |ot2:42|ot1: |ar1:مرحبا");
    // Digits after Arabic in an English paragraph belong to the Arabic
    // (W2), so they sit to its left rather than staying in the English.
    same("abc مرحبا 123 def", "ot0:abc |ot2:123|ot1: |ar1:مرحبا|ot0: def");
    same("שלום 123 עולם", "he1:םלוע|ot1: |ot2:123|ot1: |he1:םולש");
    // A number's own separators and terminators travel with it.
    same("مرحبا 1,234.50 عالم",
         "ar1:عالم|ot1: |ot2:1,234.50|ot1: |ar1:مرحبا");
    same("price $100 مرحبا", "ot0:price $100 |ar1:مرحبا");
    // Arabic-Indic digits, handed over backwards on purpose: the
    // library flips a label holding an Arabic codepoint, and the flip
    // is what makes these read ١٢٣.
    same("عدد ١٢٣ ملفا", "ar1:ملفا|ot1: |an2:٣٢١|ot1: |ar1:عدد");
    same("عدد ١٢٣,٤٥٦ ملفا",
         "ar1:ملفا|ot1: |an2:٣٢١|ot2:,|an2:٦٥٤|ot1: |ar1:عدد");
    // A leading number doesn't decide the paragraph; the first strong
    // character does.
    same("3 ملفات", "ar1:ملفات|ot1: |ot2:3");
    same("ملفات 3", "ot2:3|ot1: |ar1:ملفات");
}

static void test_punctuation_and_brackets() {
    std::printf("-- punctuation and brackets\n");
    // A parenthetical keeps its brackets facing the right way in both
    // paragraph directions. The odd-level brackets mirror, which is why
    // the right-to-left case doesn't draw them inside out.
    same("(مرحبا)", "ot1:(|ar1:مرحبا|ot1:)");
    same("مرحبا (hello) عالم", "ar1:عالم|ot1: (|ot2:hello|ot1:) |ar1:مرحبا");
    same("Hello (שלום) today", "ot0:Hello (|he1:םולש|ot0:) today");
    // Sentence punctuation lands at the end a reader finishes at.
    same("שלום!", "ot1:!|he1:םולש");
    same("Hello שלום!", "ot0:Hello |he1:םולש|ot0:!");
    // An Arabic comma belongs to its word, so the shaper takes both.
    same("مرحبا، بالعالم", "ar1:بالعالم|ot1: |ar1:مرحبا،");
    same("abc - مرحبا - def", "ot0:abc - |ar1:مرحبا|ot0: - def");
    same("مرحبا - عالم", "ar1:عالم|ot1: - |ar1:مرحبا");
}

static void test_clusters_do_not_come_apart() {
    std::printf("-- clusters do not come apart\n");
    // Vowel points ride on their letter through the reversal.
    same("שָׁלוֹם עולם", "he1:םלוע|ot1: |he1:םוֹלשָׁ");
    // A family and a flag are one neutral each, so neither scatters.
    same("Hello 👨‍👩‍👧‍👦 שלום 🇨🇦 today",
         "ot0:Hello 👨‍👩‍👧‍👦 |he1:םולש|ot0: 🇨🇦 today");
}

static void test_a_title_keeps_its_paths_whole() {
    std::printf("-- a title keeps its paths whole\n");
    // The screenshot's own shapes. A path and a branch name each travel
    // as one piece, at the place the Arabic around them gives them,
    // rather than as neutrals the paragraph can scatter.
    same("إصلاح تسجيل الدخول في src/auth/login.cpp على fix/login-42",
         "ot1:fix/login-42|ot1: |ar1:على|ot1: |ot1:src/auth/login.cpp|ot1: "
         "|ar1:في|ot1: |ar1:الدخول|ot1: |ar1:تسجيل|ot1: |ar1:إصلاح");
    // Hebrew prefix and all: the letter joined to the path by a hyphen
    // belongs to the sentence, so it stays on the sentence's side.
    same("תיקון ההתחברות ב-src/auth/login.cpp על fix/login-42",
         "ot1:fix/login-42|ot1: |he1:לע|ot1: |ot2:src/auth/login.cpp|ot1:-"
         "|he1:ב|ot1: |he1:תורבחתהה|ot1: |he1:ןוקית");
    // Leading punctuation is the case plain UAX #9 gets wrong for a
    // reader: `~/` resolves with the paragraph and draws as `/~`.
    same("إصلاح ~/projects/hanabi/src/auth.cpp!",
         "ot1:!|ot1:~/projects/hanabi/src/auth.cpp|ot1: |ar1:إصلاح");
    same("مرحبا #""42 عالم", "ar1:عالم|ot1: |ot1:#""42|ot1: |ar1:مرحبا");
    // A bracket around a path mirrors with the text around it, and a
    // number after one doesn't join it.
    same("مرحبا (src/auth.cpp) عالم",
         "ar1:عالم|ot1: (|ot1:src/auth.cpp|ot1:) |ar1:مرحبا");
    same("مرحبا src/auth.cpp 42 ملفا",
         "ar1:ملفا|ot1: |ot2:42|ot1: |ot1:src/auth.cpp|ot1: |ar1:مرحبا");
    // A name standing first makes the line left to right, and prose
    // with a slash in it isn't a name.
    same("fix/login-42 إصلاح التسجيل",
         "ot0:fix/login-42|ot0: |ar1:التسجيل|ot1: |ar1:إصلاح");
    same("مرحبا/عالم اليوم", "ar1:اليوم|ot1: |ar1:عالم|ot1:/|ar1:مرحبا");
    // Truncation happened in logical order, so the ellipsis sits where
    // the line ends -- at the left of an Arabic title, outside the path
    // it cut.
    same("إصلاح الدخول في src/auth/lo…",
         "ot1:…|ot1:src/auth/lo|ot1: |ar1:في|ot1: |ar1:الدخول|ot1: |ar1:إصلاح");
}

static void test_a_field_can_choose_its_own_direction() {
    std::printf("-- a field can choose its own direction\n");
    using ecs::bidi::Direction;
    CHECK(ecs::bidi::direction_of("42 ملفات") == Direction::RightToLeft);
    CHECK(ecs::bidi::direction_of("42 files") == Direction::LeftToRight);
    CHECK(ecs::bidi::direction_of("42 / 3") == Direction::LeftToRight);
    // A path as its own field: the Arabic folder reads properly inside
    // its stretch and the segments around it don't move, then the
    // counts stay after the path where the row put them.
    same("src/المصادقة/login.cpp   +12",
         "ot0:src/|ar0:المصادقة|ot0:/login.cpp|ot0:   +12",
         Direction::LeftToRight);
    // The same words under a title's direction, for a wrapped second
    // line that happens to start with a file name.
    same("src/auth.cpp اليوم", "ar1:اليوم|ot1: |ot1:src/auth.cpp",
         Direction::RightToLeft);
    same("src/auth.cpp اليوم", "ot0:src/auth.cpp|ot0: |ar1:اليوم");
}

int main() {
    std::printf("=== bidi preview tests ===\n");
    test_english_keeps_its_label();
    test_mixed_sentences_order_both_ways();
    test_numbers_read_forwards_and_sit_right();
    test_punctuation_and_brackets();
    test_clusters_do_not_come_apart();
    test_a_title_keeps_its_paths_whole();
    test_a_field_can_choose_its_own_direction();
    if (g_failures == 0) {
        std::printf("ALL BIDI PREVIEW TESTS PASSED\n");
        return 0;
    }
    std::printf("%d BIDI PREVIEW TEST(S) FAILED\n", g_failures);
    return 1;
}
