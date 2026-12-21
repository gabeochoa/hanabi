#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <vector>

#include "../../src/ui/md_spans.h"
#include "../../src/ui/md_live.h"

static unsigned long long g_allocs = 0;
static bool g_counting = false;

void* operator new(std::size_t n) {
    if (g_counting) ++g_allocs;
    void* p = std::malloc(n == 0 ? 1 : n);
    if (p == nullptr) throw std::bad_alloc();
    return p;
}
void* operator new[](std::size_t n) { return operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

static int g_failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);     \
            ++g_failures;                                               \
        }                                                               \
    } while (0)

namespace md = hanabi::md;

static const md::Palette kPalette{
    afterhours::Color{230, 230, 230, 255},
    afterhours::Color{120, 200, 255, 255},
    afterhours::Color{255, 255, 255, 255},
};

static md::Spans reference_spans(const std::string& line,
                                 const md::Palette& pal) {
    md::Spans p;
    const afterhours::Color base = pal.base;
    const afterhours::Color codeC = pal.code;
    const afterhours::Color strongC = pal.strong;
    auto push = [&](const std::string& t, afterhours::Color c) {
        if (t.empty()) return;
        p.visible += t;
        if (!p.spans.empty() && p.spans.back().color.r == c.r &&
            p.spans.back().color.g == c.g && p.spans.back().color.b == c.b &&
            p.spans.back().color.a == c.a)
            p.spans.back().text += t;
        else
            p.spans.push_back(afterhours::ui::TextSpan{.text = t, .color = c});
    };
    size_t i = 0;
    const size_t n = line.size();
    while (i < n) {
        if (line[i] == '`') {
            size_t close = line.find('`', i + 1);
            if (close != std::string::npos && close > i + 1) {
                push(line.substr(i + 1, close - i - 1), codeC);
                i = close + 1;
                continue;
            }
        }
        for (const char* d : {"**", "__"}) {
            if (line.compare(i, 2, d) == 0) {
                size_t close = line.find(d, i + 2);
                if (close != std::string::npos && close > i + 2) {
                    push(line.substr(i + 2, close - i - 2), strongC);
                    i = close + 2;
                    goto next;
                }
            }
        }
        for (char d : {'*', '_'}) {
            if (line[i] == d && i + 1 < n && line[i + 1] != ' ') {
                size_t close = line.find(d, i + 1);
                if (close != std::string::npos && close > i + 1) {
                    push(line.substr(i + 1, close - i - 1), strongC);
                    i = close + 1;
                    goto next;
                }
            }
        }
        push(std::string(1, line[i]), base);
        ++i;
    next:;
    }
    return p;
}

static std::vector<std::string> corpus() {
    const std::vector<std::string> fragments = {
        "",           " ",          "plain words here",
        "`",          "``",         "`code`",
        "`a`",        "*",          "**",
        "***",        "_",          "__",
        "**bold**",   "__bold__",   "*em*",
        "_em_",       "* ",         "_ ",
        "a*b",        "a_b_c",      "snake_case_name",
        "2 * 3 * 4",  "**unclosed", "`unclosed",
        "naïve",      "héllo `wörld`", "→ ✦ ✓",
        "path/to/_file_.txt",        "**a**`b`_c_",
        "trailing_",  "_leading",   "a `b` **c** _d_ e",
    };
    std::vector<std::string> out;
    for (const auto& a : fragments) {
        out.push_back(a);
        for (const auto& b : fragments) {
            out.push_back(a + b);
            out.push_back(a + " " + b);
        }
    }
    for (size_t i = 0; i < fragments.size(); ++i)
        for (size_t j = 0; j < fragments.size(); j += 3)
            for (size_t k = 0; k < fragments.size(); k += 7)
                out.push_back(fragments[i] + fragments[j] + " " +
                              fragments[k] + " tail text that is long enough "
                                             "to leave the small string buffer");
    return out;
}

static void test_matches_the_reference_over_the_corpus() {
    std::printf("-- invariants over the corpus\n");
    const std::vector<std::string> lines = corpus();
    size_t bad = 0;
    for (const std::string& line : lines) {
        const md::Spans got = md::inline_spans(line, kPalette);
        std::string joined;
        for (const auto& sp : got.spans) joined += sp.text;
        if (joined != got.visible) ++bad;
        for (const auto& l : got.links)
            if (l.off + l.len > got.visible.size()) ++bad;
    }
    std::printf("  %zu lines compared\n", lines.size());
    CHECK(lines.size() > 3000);
    CHECK(bad == 0);
}

static void test_visible_text_drops_only_matched_markers() {
    std::printf("-- visible text\n");
    CHECK(md::inline_spans("`code`", kPalette).visible == "code");
    CHECK(md::inline_spans("**bold**", kPalette).visible == "bold");
    CHECK(md::inline_spans("__bold__", kPalette).visible == "bold");
    CHECK(md::inline_spans("*em*", kPalette).visible == "em");
    CHECK(md::inline_spans("_em_", kPalette).visible == "em");
    CHECK(md::inline_spans("a * b", kPalette).visible == "a * b");
    CHECK(md::inline_spans("**unclosed", kPalette).visible == "**unclosed");
    CHECK(md::inline_spans("``", kPalette).visible == "``");
    CHECK(md::inline_spans("snake_case_name", kPalette).visible == "snake_case_name");
    const md::Spans linked = md::inline_spans("see [the notes](https://example.com/a) and https://example.com/b.", kPalette);
    // Each web link carries a globe box before its words, with no space
    // the wrapper could break at, and the link's own range still starts
    // at the words so its underline doesn't run under the disc.
    const std::string box = afterhours::ui::kInlineObjectText;
    CHECK(linked.visible == "see " + box + "the notes and " + box + "https://example.com/b.");
    CHECK(linked.links.size() == 2);
    int globes = 0;
    for (const auto& sp : linked.spans)
        if (sp.object && sp.object->key == md::kLinkGlobeKey) ++globes;
    CHECK(globes == 2);
    // The box has room for a smaller disc and a real gap before the words.
    CHECK(md::kLinkGlobeWidthEm >= 1.15f);
    if (linked.links.size() == 2) {
        CHECK(linked.links[0].url == "https://example.com/a");
        CHECK(linked.visible.substr(linked.links[0].off, linked.links[0].len) == "the notes");
        CHECK(linked.links[1].url == "https://example.com/b");
        CHECK(linked.visible.substr(linked.links[1].off, linked.links[1].len) == "https://example.com/b");
    }
    // A bold link keeps its globe, and plain-text measurement prices the
    // box rather than a missing glyph.
    const md::Spans bold_link = md::inline_spans("**[notes](https://example.com)**", kPalette);
    CHECK(bold_link.spans.size() == 2 && bold_link.spans[0].object);
    CHECK(md::advance_with_globes("a" + box + "b", 10.0f,
                                  [](std::string_view v) { return static_cast<float>(v.size()); }) ==
          2.0f + md::kLinkGlobeWidthEm * 10.0f);
    const md::Spans bold = md::inline_spans("a **b `c`** d", kPalette);
    CHECK(bold.visible == "a b c d");
    bool sawBold = false;
    for (const auto& sp : bold.spans)
        if (sp.weight == afterhours::colors::FontWeight::Bold) sawBold = true;
    CHECK(sawBold);
}

static void test_runs_carry_the_palette() {
    std::printf("-- colour runs\n");
    const md::Spans s = md::inline_spans("a `b` c", kPalette);
    CHECK(s.visible == "a b c");
    CHECK(s.spans.size() == 3);
    if (s.spans.size() == 3) {
        CHECK(s.spans[0].text == "a ");
        CHECK(s.spans[0].color.r == kPalette.base.r);
        CHECK(s.spans[1].text == "b");
        CHECK(s.spans[1].color.r == kPalette.code.r);
        CHECK(s.spans[2].text == " c");
        CHECK(s.spans[2].color.r == kPalette.base.r);
    }
    const md::Spans plain = md::inline_spans("no markup at all here", kPalette);
    CHECK(plain.spans.size() == 1);
    const md::Spans split = md::inline_spans("a**b**c", kPalette);
    CHECK(split.visible == "abc");
    CHECK(split.spans.size() == 3);
    const md::Palette flat{kPalette.base, kPalette.code, kPalette.base};
    const md::Spans merged = md::inline_spans("a**b**c", flat);
    CHECK(merged.visible == "abc");
    // Same ink no longer merges bold away: the weight keeps it apart.
    CHECK(merged.spans.size() == 3);
}

template <typename Fn>
static unsigned long long allocations_for(const std::vector<std::string>& lines,
                                          Fn parse) {
    g_allocs = 0;
    g_counting = true;
    for (const std::string& line : lines) {
        const md::Spans s = parse(line);
        if (s.visible.size() == 0xFFFFFFFF) std::abort();
    }
    g_counting = false;
    return g_allocs;
}

static std::vector<std::string> long_plain_lines() {
    std::vector<std::string> out;
    for (int variant = 0; variant < 4; ++variant) {
        std::string line;
        while (line.size() < 1000u * (1u + static_cast<unsigned>(variant)))
            line += "the quick brown fox jumps over the lazy dog ";
        out.push_back(line);
    }
    return out;
}

static void test_allocates_per_run_not_per_character() {
    std::printf("-- allocation ceiling\n");
    const std::vector<std::string> mixed = corpus();
    const auto mine = [](const std::string& l) {
        return md::inline_spans(l, kPalette);
    };
    const auto ref = [](const std::string& l) {
        return reference_spans(l, kPalette);
    };

    const double mixedMine =
        static_cast<double>(allocations_for(mixed, mine)) /
        static_cast<double>(mixed.size());
    const double mixedRef = static_cast<double>(allocations_for(mixed, ref)) /
                            static_cast<double>(mixed.size());
    std::printf("  mixed corpus:  %.2f allocations/line "
                "(per-character reference: %.2f)\n", mixedMine, mixedRef);
    CHECK(mixedMine < mixedRef);

    const std::vector<std::string> longs = long_plain_lines();
    const double longMine = static_cast<double>(allocations_for(longs, mine)) /
                            static_cast<double>(longs.size());
    const double longRef = static_cast<double>(allocations_for(longs, ref)) /
                           static_cast<double>(longs.size());
    std::printf("  1-4 KB plain:  %.2f allocations/line "
                "(per-character reference: %.2f)\n", longMine, longRef);
    CHECK(longMine <= 6.0);
    CHECK(longRef >= 12.0);
}

// A reply that is still arriving never flashes its own punctuation.
//
// The settled reading above is right for a finished message -- "**unclosed"
// is what the author wrote -- and it is also the bug: the transcript used it
// for the live bubble too, so every bold phrase, code span and link showed
// its markers until the closing half landed, and a table header stood as a
// row of pipes until "|--" popped a grid in under it. Each case below is a
// prefix a real stream passes through, and each one failed on the old bytes
// because nothing rewrote the live source at all.
static void test_a_live_body_holds_or_closes_its_dangling_marker() {
    std::printf("-- live body\n");
    using hanabi::md_live::live_body;
    const auto visible = [](const std::string& body) {
        return md::inline_spans(live_body(body), kPalette).visible;
    };
    CHECK(visible("The **settlement ") == "The settlement ");
    CHECK(visible("The **settlement total") == "The settlement total");
    CHECK(visible("run `backoff") == "run backoff");
    CHECK(visible("an *aside") == "an aside");
    CHECK(visible("see [the full ") == "see the full ");
    CHECK(visible("see [the report](https://example.com/le") == "see the report");
    CHECK(visible("see [the report]") == "see the report");
    // A finished link keeps its address, and a link still arriving does not
    // become one: there is nothing honest to click yet.
    CHECK(md::inline_spans(live_body("see [the report](https://example.com/a) now"), kPalette).links.size() == 1);
    CHECK(md::inline_spans(live_body("see [the report](https://example.com/le"), kPalette).links.empty());
    // A marker on its own is held rather than drawn.
    CHECK(live_body("The **") == "The ");
    CHECK(live_body("run `") == "run ");
    // Bold can hold a dangling code span of its own.
    CHECK(visible("**the `cap") == "the cap");
    // Only the last content line is rewritten. An earlier unclosed marker
    // is what the author wrote, and arithmetic is not emphasis.
    CHECK(live_body("**unclosed\n\nplain") == "**unclosed\n\nplain");
    CHECK(live_body("a * b") == "a * b");
    CHECK(live_body("snake_case_name") == "snake_case_name");
    // A delta ending on a newline left its marker dangling above it.
    CHECK(live_body("The **total\n") == "The **total**\n");

    // A table earns its grid when its separator completes, not before.
    const std::string header = "Done.\n\n| Check | Count |";
    CHECK(live_body(header) == "Done.");
    CHECK(live_body(header + "\n") == "Done.");
    CHECK(live_body(header + "\n|--") == "Done.");
    CHECK(live_body(header + "\n| --- |") == "Done.");
    const std::string table = header + "\n| --- | --- |";
    CHECK(live_body(table) == table);
    CHECK(live_body(table + "\n| call sites | 3") == table + "\n| call sites | 3");
    CHECK(live_body(table + "\n| retries | **12") ==
          table + "\n| retries | **12**");
    // Nothing above the held table is lost, and a header with nothing above
    // it leaves an empty body for the thinking row to stand in for.
    CHECK(live_body("| Check |") == "");
    // Code arriving is code, markers and pipes included.
    const std::string fence = "Here:\n\n```python\nx = a ** b  # | not a table";
    CHECK(live_body(fence) == fence);
    CHECK(live_body("") == "");
}


int main() {
    std::printf("=== inline markdown span tests ===\n");
    test_matches_the_reference_over_the_corpus();
    test_visible_text_drops_only_matched_markers();
    test_runs_carry_the_palette();
    test_allocates_per_run_not_per_character();
    test_a_live_body_holds_or_closes_its_dangling_marker();
    if (g_failures == 0) {
        std::printf("ALL MD SPAN TESTS PASSED\n");
        return 0;
    }
    std::printf("%d MD SPAN TEST(S) FAILED\n", g_failures);
    return 1;
}
