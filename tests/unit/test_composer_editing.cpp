#include <cstdio>
#include <string>

#include "../../src/ui/composer_editing.h"

// The composer's markdown manners, held to plain text: what these
// functions answer is exactly what gets sent, so every case spells the
// whole draft and the caret rather than a property of them.

namespace ce = hanabi::composer_editing;

static int failures = 0;
static void check(const char* what, const std::optional<ce::Edit>& got,
                  const std::string& text, std::size_t caret) {
    if (!got || got->text != text || got->caret != caret) {
        std::printf("  FAIL: %s\n    want \"%s\" caret %zu\n    got  %s\n",
                    what, text.c_str(), caret,
                    got ? ("\"" + got->text + "\" caret " +
                           std::to_string(got->caret))
                              .c_str()
                        : "nothing");
        ++failures;
    }
}
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

static std::optional<ce::Edit> enter_at_end(const std::string& text) {
    return ce::newline(text, text.size(), text.size());
}

static void test_a_list_continues_at_its_own_depth_and_in_its_own_spelling() {
    check("bullet", enter_at_end("- apples"), "- apples\n- ", 11);
    check("nested bullet", enter_at_end("- fruit\n    * pears"),
          "- fruit\n    * pears\n    * ", 26);
    check("ordered", enter_at_end("3) third"), "3) third\n4) ", 12);
    check("ordered rolls a digit", enter_at_end("9. ninth"),
          "9. ninth\n10. ", 13);
    check("a ticked task begets an unticked one",
          enter_at_end("- [x] water the plants"),
          "- [x] water the plants\n- [ ] ", 29);
    check("the caret splits an item where it stands",
          ce::newline("- apples and pears", 8, 8), "- apples\n-  and pears",
          11);
    // Words selected across the break are gone first, as the widget
    // deleted them, and the rest of the item rides the new marker.
    check("a selection goes before the next item arrives",
          ce::newline("- apples and pears", 8, 13), "- apples\n- pears", 11);
}

static void test_splitting_an_ordered_list_renumbers_what_follows() {
    const std::string list = "1. one\n2. two\n  - nested\n\n3. three";
    check("followers move up, nested and blank lines ride along",
          ce::newline(list, 6, 6),
          "1. one\n2. \n3. two\n  - nested\n\n4. three", 10);
    const std::string then = "1. one\n\nA paragraph.\n\n7. chosen";
    check("a paragraph ends the renumbering", ce::newline(then, 6, 6),
          "1. one\n2. \n\nA paragraph.\n\n7. chosen", 10);
}

static void test_return_on_an_empty_item_steps_back_out() {
    check("nested comes out a level", enter_at_end("- fruit\n    - "),
          "- fruit\n  - ", 12);
    check("the outermost leaves the list", enter_at_end("- fruit\n- "),
          "- fruit\n", 8);
    check("a tab is a level", enter_at_end("\t- "), "- ", 2);
    check("an empty task leaves too", enter_at_end("- [ ] "), "", 0);
}

static void test_code_keeps_its_indent_and_never_continues_a_list() {
    check("a fence closes itself", enter_at_end("```cpp"),
          "```cpp\n\n```", 7);
    check("an indented fence keeps its depth", enter_at_end("- item\n  ```"),
          "- item\n  ```\n  \n  ```", 15);
    CHECK(!enter_at_end("```\ncode").has_value());
    check("indented code stays indented",
          ce::newline("```\n    run();\n```", 14, 14),
          "```\n    run();\n    \n```", 19);
    check("a dash in code is code",
          ce::newline("```\n  - not a list\n```", 18, 18),
          "```\n  - not a list\n  \n```", 21);
    // The closing fence breaks ordinarily, and so does a fence that's
    // already closed further down.
    CHECK(!ce::newline("```\ncode\n```", 12, 12).has_value());
    CHECK(!ce::newline("```cpp\ncode\n```", 6, 6).has_value());
    CHECK(!enter_at_end("````\n``` inside").has_value());
}

static void test_ordinary_text_gets_an_ordinary_newline() {
    CHECK(!enter_at_end("a sentence").has_value());
    CHECK(!enter_at_end("well-known").has_value());
    CHECK(!enter_at_end("3.5 apples").has_value());
    CHECK(!enter_at_end("").has_value());
    // Breaking before the marker is the person's own edit.
    CHECK(!ce::newline("- apples", 1, 1).has_value());
    CHECK(!ce::newline("- apples", 0, 0).has_value());
}

static void test_tab_nests_only_where_nesting_means_something() {
    check("an item nests whole", ce::indent("- apples", 8, std::nullopt, false),
          "  - apples", 10);
    check("and comes back out",
          ce::indent("  - apples", 10, std::nullopt, true), "- apples", 8);
    CHECK(!ce::indent("- apples", 8, std::nullopt, true).has_value());
    CHECK(!ce::indent("a sentence", 4, std::nullopt, false).has_value());
    CHECK(!ce::indent("a sentence", 4, std::nullopt, true).has_value());

    const std::string list = "- one\n- two\n- three";
    auto moved = ce::indent(list, 11, 0, false);
    check("a selection moves every line it touches", moved,
          "  - one\n  - two\n- three", 15);
    CHECK(moved && moved->anchor == 0);
    // A selection ending at a line's start leaves that line alone.
    check("the line a selection ends on the edge of stays",
          ce::indent(list, 6, 0, false), "  - one\n- two\n- three", 8);
    check("code takes spaces at the caret",
          ce::indent("```\nrun();\n```", 4, std::nullopt, false),
          "```\n  run();\n```", 6);
    check("selected code indents by line",
          ce::indent("```\na();\nb();\n```", 12, 4, false),
          "```\n  a();\n  b();\n```", 16);
    check("shift-tab takes a level off code",
          ce::indent("```\n    a();\n```", 12, std::nullopt, true),
          "```\n  a();\n```", 10);
}

static void test_typing_a_marker_wraps_the_selection() {
    auto italic = ce::wrap("make this count", 9, 5, '*');
    check("emphasis keeps the words selected", italic, "make *this* count",
          10);
    CHECK(italic && italic->anchor == 6);
    auto bold = ce::wrap(italic->text, italic->caret, *italic->anchor, '*');
    check("a second marker makes it bold", bold, "make **this** count", 11);
    CHECK(bold && bold->anchor == 7);
    check("brackets pair up", ce::wrap("see this", 8, 4, '('), "see (this)", 9);
    check("inline code", ce::wrap("run make test now", 13, 4, '`'),
          "run `make test` now", 14);
    // The caret stays on the end it was on.
    auto backwards = ce::wrap("make this count", 5, 9, '_');
    check("a backwards selection keeps its direction", backwards,
          "make _this_ count", 6);
    CHECK(backwards && backwards->anchor == 10);
    check("several lines and a backtick make a fence",
          ce::wrap("try:\na();\nb();\nplease", 14, 5, '`'),
          "try:\n```\na();\nb();\n```\nplease", 18);
    check("a fence inside a sentence gets its own lines",
          ce::wrap("try a();\nb(); please", 13, 4, '`'),
          "try \n```\na();\nb();\n```\n please", 18);
    CHECK(!ce::wrap("abc", 1, 1, '*').has_value());
    CHECK(!ce::wrap("abc", 3, 0, 'x').has_value());
    // Byte offsets, so a selection around an accented word stays whole.
    check("accented words wrap whole",
          ce::wrap("un caf\xc3\xa9 svp", 8, 3, '*'), "un *caf\xc3\xa9* svp",
          9);
}

int main() {
    std::printf("=== test_composer_editing ===\n");
    test_a_list_continues_at_its_own_depth_and_in_its_own_spelling();
    test_splitting_an_ordered_list_renumbers_what_follows();
    test_return_on_an_empty_item_steps_back_out();
    test_code_keeps_its_indent_and_never_continues_a_list();
    test_ordinary_text_gets_an_ordinary_newline();
    test_tab_nests_only_where_nesting_means_something();
    test_typing_a_marker_wraps_the_selection();
    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
