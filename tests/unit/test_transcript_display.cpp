#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ui/transcript_display.h"

namespace td = hanabi::transcript_display;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

int main() {
    std::printf("=== test_transcript_display ===\n");
    const td::Tools modes[] = {td::Tools::ShowAll, td::Tools::HideSuccessful,
                               td::Tools::HideAll, td::Tools::Zen};
    // The safety line, every mode and both success answers: no mode may
    // hide an approval, a question or an error, and none may hide the
    // conversation or a reply's own cards either.
    for (const td::Tools m : modes) {
        CHECK(!td::hides(m, td::Row::Safety));
        CHECK(!td::hides(m, td::Row::Safety, true));
        CHECK(!td::hides(m, td::Row::Speech));
        CHECK(!td::hides(m, td::Row::Content));
        CHECK(td::tools_from(td::tools_id(m)) == m);
    }
    CHECK(!td::hides(td::Tools::ShowAll, td::Row::Tool, true));
    CHECK(!td::hides(td::Tools::ShowAll, td::Row::Thinking));
    // Hide successful means completed and nothing else: a running or
    // cancelled call hasn't succeeded, so it keeps its row.
    CHECK(td::hides(td::Tools::HideSuccessful, td::Row::Tool, true));
    CHECK(!td::hides(td::Tools::HideSuccessful, td::Row::Tool, false));
    CHECK(!td::hides(td::Tools::HideSuccessful, td::Row::Thinking));
    CHECK(!td::hides(td::Tools::HideSuccessful, td::Row::Delivery));
    CHECK(td::hides(td::Tools::HideAll, td::Row::Tool, false));
    CHECK(!td::hides(td::Tools::HideAll, td::Row::Thinking));
    CHECK(!td::hides(td::Tools::HideAll, td::Row::Quiet));
    CHECK(td::hides(td::Tools::Zen, td::Row::Tool, false));
    CHECK(td::hides(td::Tools::Zen, td::Row::Thinking));
    CHECK(td::hides(td::Tools::Zen, td::Row::Delivery));
    CHECK(td::hides(td::Tools::Zen, td::Row::Quiet));
    // A settings file from a later build reads as the default, not a mode
    // this one doesn't have.
    CHECK(td::tools_from("whisper") == td::Tools::ShowAll);
    CHECK(td::streaming_from("sentence") == td::Streaming::Live);

    CHECK(!td::folds_background(false, 12, true));
    CHECK(!td::folds_background(true, 12, false));
    CHECK(td::folds_background(true, 12, true));
    CHECK(!td::folds_background(true, td::kShortUpdateChars + 1, true));

    // Streaming: live draws what's there, paragraph draws what's finished,
    // and a whole turn draws nothing until it settles.
    const std::string body = "## Ledger\n\nThe total matches, and";
    CHECK(td::streamed(body, td::Streaming::Live) == body);
    CHECK(td::streamed(body, td::Streaming::Turn).empty());
    CHECK(td::streamed(body, td::Streaming::Paragraph) == "## Ledger");
    CHECK(td::streamed("One paragraph, still arriving",
                       td::Streaming::Paragraph)
              .empty());
    CHECK(td::streamed("First.\n\nSecond.\n\nThird, part",
                       td::Streaming::Paragraph) == "First.\n\nSecond.");
    // A table has no blank line inside it, so it arrives whole.
    CHECK(td::streamed("Intro.\n\n| a | b |\n| - | - |\n| 1 |",
                       td::Streaming::Paragraph) == "Intro.");
    // Blank lines inside a fence are code, and the closing fence finishes
    // the block without waiting for what follows it.
    CHECK(td::streamed("Intro.\n\n```\nx = 1\n\ny =",
                       td::Streaming::Paragraph) == "Intro.");
    CHECK(td::streamed("Intro.\n\n```\nx = 1\n\ny = 2\n```\nAfter",
                       td::Streaming::Paragraph) ==
          "Intro.\n\n```\nx = 1\n\ny = 2\n```");
    CHECK(td::streamed("", td::Streaming::Paragraph).empty());

    // Turn stepping over prompts at 0, 10 and 25.
    const std::vector<std::size_t> prompts{0, 10, 25};
    CHECK(td::turn_target(prompts, 18, 40.0f, -1) == std::optional<std::size_t>(10));
    CHECK(td::turn_target(prompts, 10, 0.0f, -1) == std::optional<std::size_t>(0));
    CHECK(td::turn_target(prompts, 10, 90.0f, -1) == std::optional<std::size_t>(10));
    CHECK(td::turn_target(prompts, 10, 0.0f, 1) == std::optional<std::size_t>(25));
    CHECK(td::turn_target(prompts, 18, 0.0f, 1) == std::optional<std::size_t>(25));
    CHECK(!td::turn_target(prompts, 0, 0.0f, -1));
    CHECK(!td::turn_target(prompts, 30, 0.0f, 1));
    CHECK(!td::turn_target({}, 0, 0.0f, 1));
    // A thread whose first prompt isn't its first row: previous above it
    // has nowhere to go, next still finds it.
    CHECK(!td::turn_target({4}, 1, 0.0f, -1));
    CHECK(td::turn_target({4}, 1, 0.0f, 1) == std::optional<std::size_t>(4));

    if (failures != 0) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("ok\n");
    return 0;
}
