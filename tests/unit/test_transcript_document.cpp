#include <cstdio>
#include <string>

#include "../../src/ui/transcript_document.h"

static int failures = 0;
#define CHECK(value)                                                       \
    do {                                                                   \
        if (!(value)) {                                                    \
            std::printf("FAIL: %s line %d\n", #value, __LINE__);           \
            ++failures;                                                    \
        }                                                                  \
    } while (0)

namespace doc = hanabi::transcript_document;

int main() {
    // The rich reply the windowed proof streams: every shape in it has
    // to survive as itself, because the old tree flattened the lot
    // into buttons and dropped the table's body on the floor.
    const auto blocks = doc::parse(
        "## Ledger check\n\n"
        "The **settlement total** matches, and "
        "[the full report](https://example.com/ledger) names every row.\n\n"
        "| Check | Count | Status |\n| --- | --- | --- |\n"
        "| call sites | 3 | open |\n| retries | 12 | done |\n\n"
        "```python\ndef backoff(attempt, cap_ms=5000):\n"
        "    # doubles from 200ms\n"
        "    return min(cap_ms, 200 * 2 ** attempt)\n```\n\n"
        "Nothing else needs you.");
    CHECK(blocks.size() == 5);
    CHECK(blocks[0].kind == doc::Kind::Heading && blocks[0].level == 2);
    CHECK(blocks[0].text == "Ledger check");
    CHECK(blocks[1].kind == doc::Kind::Paragraph);
    CHECK(blocks[1].text ==
          "The settlement total matches, and the full report names every row.");
    CHECK(blocks[1].links.size() == 1);
    CHECK(blocks[1].links[0].label == "the full report");
    CHECK(blocks[1].links[0].url == "https://example.com/ledger");
    CHECK(blocks[2].kind == doc::Kind::Table && blocks[2].rows.size() == 3);
    CHECK(blocks[2].rows[0][1] == "Count");
    CHECK(blocks[2].rows[2][0] == "retries" && blocks[2].rows[2][2] == "done");
    CHECK(blocks[3].kind == doc::Kind::Code && blocks[3].label == "python");
    CHECK(blocks[3].text.find("    # doubles from 200ms") != std::string::npos);
    CHECK(blocks[4].text == "Nothing else needs you.");

    // A list is one list across its spacing, numbering and nesting
    // included; a quote is one quote; a rule says nothing.
    const auto list = doc::parse(
        "Ruled out:\n\n1. The `cache`, which was warm\n2. The pool\n"
        "  - and its threads\n\n> The trace says otherwise.\n"
        "> Twice.\n\n---\n\n##### A deep heading ##\n");
    CHECK(list.size() == 4);
    CHECK(list[1].kind == doc::Kind::List && list[1].items.size() == 3);
    CHECK(list[1].items[0].marker == "1.");
    CHECK(list[1].items[0].text == "The cache, which was warm");
    CHECK(list[1].items[2].level == 1);
    CHECK(list[2].kind == doc::Kind::Quote);
    CHECK(list[2].text == "The trace says otherwise.\nTwice.");
    CHECK(list[3].kind == doc::Kind::Heading && list[3].level == 5);
    CHECK(list[3].text == "A deep heading");

    // Half-arrived shapes stay readable rather than vanishing: the
    // live row is in the document too.
    const auto live = doc::parse("Working on it.\n\n```sh\nmake tea\n");
    CHECK(live.size() == 2 && live[1].kind == doc::Kind::Code);
    CHECK(live[1].text == "make tea");

    // An escaped pipe is cell text, an image keeps its alt, and a
    // pipe in ordinary prose doesn't invent a table.
    const auto mixed = doc::parse(
        "a | b in prose\n\n| Name | Note |\n|---|---|\n| x \\| y | `z` |\n\n"
        "![A shard map](https://example.com/map.png)\n");
    CHECK(mixed.size() == 3);
    CHECK(mixed[0].kind == doc::Kind::Paragraph);
    CHECK(mixed[1].rows[1][0] == "x | y" && mixed[1].rows[1][1] == "z");
    CHECK(mixed[2].kind == doc::Kind::Image);
    CHECK(mixed[2].text == "A shard map");

    // The reader's own message: blank lines break paragraphs and a
    // pasted log keeps its lines inside one of them.
    const auto plain = doc::parse_plain(
        "Can you look at **this**?\n\nline one\nline two\nline three\n");
    CHECK(plain.size() == 2);
    CHECK(plain[0].text == "Can you look at this?");
    CHECK(plain[1].text == "line one\nline two\nline three");

    CHECK(doc::line_weight(blocks[2]) > doc::line_weight(blocks[4]));
    if (failures == 0) std::printf("transcript document: ok\n");
    return failures == 0 ? 0 : 1;
}
