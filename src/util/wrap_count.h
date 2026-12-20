#pragma once

// ---------------------------------------------------------------------------
// "How many lines is this?" -- answered without building any of them.
//
// WHY THIS IS ITS OWN FILE. The only way to ask afterhours how tall a
// paragraph is at a width is `ui::wrap_text`, which returns
// std::vector<std::string> -- every wrapped line, materialised -- and the
// transcript throws all of it away one line later:
//
//     static int count_lines(const std::string& text, float w, float px) {
//         return static_cast<int>(wrapped_lines(text, w, px).size());
//     }
//
// That is afterhours_gaps.md #135. Measured on the 120-message fixture at
// 1180x949, standing still: 61.8 of those calls per frame, 3.2 KB of text
// wrapped per frame, ~9,500 heap allocations per frame -- to produce one
// integer per paragraph, for paragraphs whose text and width have not changed
// since the thread was opened.
//
// Underneath, the greedy wrapper measures the CANDIDATE LINE at every word
// boundary, and the candidate is the whole accumulated prefix. So an N-word
// line costs N measure calls on N distinct strings averaging N/2 bytes --
// quadratic in bytes -- plus, per word, one std::string for the candidate and
// a second for the segment handed to measure, then a vector of N more for the
// result. This file keeps the first cost and removes the rest.
//
// ---------------------------------------------------------------------------
// IT MUST AGREE WITH THE WRAPPER, NOT MERELY BE PLAUSIBLE.
//
// The count decides a box's HEIGHT; afterhours then wraps the same string
// again to DRAW it. If the two disagree by one line the message clips or
// leaves a gap, so this is not an estimate and an estimate would not do --
// hanabi shipped one once, it did not honour hard newlines, and a three-line
// message measured as one and clipped (the comment recording its removal is
// still in main_pane_system.h).
//
// So the break logic here is afterhours' break logic, restated over byte
// offsets instead of over strings, and `tests/unit/test_wrap_count.cpp`
// checks it differentially against `ui::detail::wrap_text_to_width` itself --
// the real vendor function, called with the same metric, over a corpus at
// every width in a sweep. Restating it is the cost of the gap: the wrapper
// and the counter share no code, so a change upstream can only be caught by
// that test. It is the reason the test compares against the vendored function
// rather than against a second copy of the rules.
//
// The reduction, for one plain single-weight run, is:
//
//   * '\n' splits the text into source lines; each contributes at least one
//     output line, and a run of spaces is a chunk like any other word.
//   * a candidate line is always a CONTIGUOUS byte range of its source line,
//     [start of the output line, end of the word being tested) -- the pending
//     whitespace between the last word and this one is inside that range, and
//     a break drops it by moving the start to the new word.
//   * a word wider than the column breaks between grapheme clusters (the
//     wrapper's change at cc889090; it used to overflow on a line of its
//     own), and the remainder can still take the words after it.
//
// Because a candidate is a contiguous range, no string has to be built to
// name one: one scratch buffer, assigned from the source, serves every probe
// and reaches its final capacity within the first paragraph.
//
// ---------------------------------------------------------------------------
// TWO SEARCHES, AND WHY THE FAST ONE IS SAFE.
//
// `wrapped_line_count_linear` probes exactly the prefixes afterhours probes,
// in the same order, so it returns the same answer under ANY metric,
// monotonic or not. It is the reference, and it is what the differential test
// pins hardest.
//
// `wrapped_line_count` finds the same break point by probing the LAST word
// first and bisecting when that overflows: O(log W) measures per output line
// instead of O(W), and -- the case that dominates a real transcript -- ONE
// measure for a source line that fits on one line, however many words it has.
//
// Bisection assumes prefix width is monotonic in prefix length. Kerning does
// not guarantee that: a pair can pull a glyph left by more than its own
// advance, so a longer prefix can be narrower than a shorter one. This is the
// same assumption src/util/ellipsize.h documents for row titles, and it is
// load-bearing in a heavier way here, because a count that comes out LOW
// clips a message rather than dropping a glyph from a title.
//
// So it is checked at runtime rather than asserted in prose:
//
//     HANABI_VERIFY_WRAP=1
//
// runs BOTH searches on every call and counts agreements and disagreements
// into `text.wrap_verified` / `text.wrap_disagree`, which `HANABI_PROF=1`
// prints. Over the transcript and sidebar perf scenarios with the app's real
// font that reads 100% agreement across ~57,000 calls; a font that broke the
// assumption would show up as a non-zero disagree count rather than as a
// clipped bubble somebody notices in a screenshot.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

#include <afterhours/src/plugins/ui/text_units.h>

#include "prof.h"

namespace hanabi::text {

// ---------------------------------------------------------------------------
// THE WIDTHS AN ANSWER HOLDS AT.
//
// The bisecting counter is a deterministic function of the text and of the
// OUTCOMES of its comparisons `measure(probe) <= max_width`. Nothing else in
// it reads the width. So if every probe that fit at `max_width` still fits at
// `w`, and every probe that overflowed still overflows, the counter run at
// `w` makes the same comparisons in the same order and returns the same
// count -- and `wrapped_line_spans`, which probes the same prefixes the same
// way, returns the same lines.
//
// That is the half-open interval
//
//     [ max{ measure(p) : p fit },  min{ measure(p) : p overflowed } )
//
// over the probes one call actually made. It needs no monotonicity of the
// metric (the bisection's OWN correctness does; see above): it is the same
// answer because it is the same computation. The natural-width rule in
// transcript_render_cache.h is the case where nothing overflowed -- hi is
// infinite and lo is the widest whole-line probe.
//
// A hard line that fits whole is probed once, so its interval starts at
// that width rather than constraining nothing.
// ---------------------------------------------------------------------------
struct FitInterval {
    // Empty by default (lo > hi): an interval nobody recorded holds nowhere.
    float lo = std::numeric_limits<float>::infinity();
    float hi = -std::numeric_limits<float>::infinity();

    static FitInterval everywhere() {
        return FitInterval{-std::numeric_limits<float>::infinity(),
                           std::numeric_limits<float>::infinity()};
    }
    bool contains(float w) const { return lo <= w && w < hi; }
    // One probe's outcome, with the SAME predicate the counter used.
    void note(float advance, float max_width) {
        if (advance <= max_width) {
            if (advance > lo) lo = advance;
        } else if (advance < hi) {
            hi = advance;
        }
    }
    // The widths where BOTH answers hold.
    void merge(const FitInterval& o) {
        lo = std::max(lo, o.lo);
        hi = std::min(hi, o.hi);
    }
};

namespace wrapdetail {

// The word (non-space run) boundaries of one source line, as [begin, end)
// offsets into the whole text. Reused across calls; a transcript paragraph
// tops out at a few dozen words, so this stops allocating almost at once.
inline std::vector<std::pair<std::size_t, std::size_t>>& word_scratch() {
    static std::vector<std::pair<std::size_t, std::size_t>> w;
    return w;
}

inline std::string& probe_scratch() {
    static std::string s;
    return s;
}

inline std::size_t next_char(const std::string& text, std::size_t at,
                             std::size_t end) {
    if (at >= end) return end;
    ++at;
    while (at < end &&
           (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80)
        ++at;
    return at;
}

inline void split_words(const std::string& text, std::size_t begin,
                        std::size_t end,
                        std::vector<std::pair<std::size_t, std::size_t>>& out) {
    out.clear();
    std::size_t i = begin;
    while (i < end) {
        if (text[i] == ' ') {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < end && text[j] != ' ') ++j;
        out.emplace_back(i, j);
        i = j;
    }
}

}  // namespace wrapdetail

namespace wrapdetail {

// One core for the counters and the spans, so the interval recorded off the
// fast counter's probes is an interval for the spans too: they are the same
// computation, differing only in what an emitted line does. `fast` bisects
// the word boundary; the linear form probes the prefixes the library probes,
// in its order, so it agrees with wrap_ranges under any metric. A word wider
// than the column breaks between graphemes in both, by the library's own
// bisection over its own split_graphemes.
template <class Measure, class Emit>
inline void wrap_impl(const std::string& text, float max_width,
                      Measure&& measure, Emit&& emit, bool fast) {
    if (text.empty() || max_width <= 0.0f) {
        emit(0, text.size());
        return;
    }
    auto& words = word_scratch();
    auto& probe = probe_scratch();
    static std::vector<afterhours::ui::UnitSpan> graphemes;
    const auto width = [&](std::size_t b, std::size_t e) {
        probe.assign(text, b, e - b);
        return measure(probe);
    };

    std::size_t lineStart = 0;
    while (true) {
        const std::size_t nl = text.find('\n', lineStart);
        const std::size_t lineEnd = (nl == std::string::npos) ? text.size() : nl;
        // The wrapper measures the whole source line first, so a line that
        // fits costs one probe and a dipping metric cannot break it.
        if (width(lineStart, lineEnd) <= max_width) {
            emit(lineStart, lineEnd);
        } else {
            split_words(text, lineStart, lineEnd, words);
            if (words.empty()) {
                emit(lineStart, lineEnd);
            } else {
                std::size_t cur = lineStart;
                std::size_t first = 0;
                const std::size_t last = words.size() - 1;
                while (true) {
                    if (width(cur, words[first].second) > max_width) {
                        const std::size_t base = cur;
                        const std::size_t wordEnd = words[first].second;
                        afterhours::ui::split_graphemes(
                            std::string_view(text).substr(base, wordEnd - base),
                            graphemes);
                        std::size_t g = 0;
                        while (width(base + graphemes[g].begin, wordEnd) >
                               max_width) {
                            std::size_t lo = g + 1;
                            std::size_t hi = graphemes.size();
                            while (lo < hi) {
                                const std::size_t mid = lo + (hi - lo + 1) / 2;
                                if (width(base + graphemes[g].begin,
                                          base + graphemes[mid - 1].end) <=
                                    max_width)
                                    lo = mid;
                                else
                                    hi = mid - 1;
                            }
                            if (lo == graphemes.size()) break;
                            emit(base + graphemes[g].begin,
                                 base + graphemes[lo - 1].end);
                            g = lo;
                        }
                        cur = base + graphemes[g].begin;
                    }
                    std::size_t lo = first;
                    if (fast) {
                        if (first < last) {
                            if (width(cur, words[last].second) <= max_width) {
                                lo = last;
                            } else {
                                std::size_t hi = last;
                                while (hi - lo > 1) {
                                    const std::size_t mid = lo + (hi - lo) / 2;
                                    if (width(cur, words[mid].second) <= max_width)
                                        lo = mid;
                                    else
                                        hi = mid;
                                }
                            }
                        }
                    } else {
                        for (std::size_t k = first + 1; k <= last; ++k) {
                            if (width(cur, words[k].second) > max_width) break;
                            lo = k;
                        }
                    }
                    if (lo == last) {
                        emit(cur, lineEnd);
                        break;
                    }
                    emit(cur, words[lo].second);
                    first = lo + 1;
                    cur = words[first].first;
                }
            }
        }
        if (nl == std::string::npos) break;
        lineStart = nl + 1;
    }
}

}  // namespace wrapdetail

// Lines `text` occupies when wrapped to `max_width` by afterhours' greedy
// wrapper, probing the same prefixes in the same order. `measure(s)` is the
// width of a single line in the same units as `max_width`.
template <class Measure>
inline int wrapped_line_count_linear(const std::string& text, float max_width,
                                     Measure&& measure) {
    int lines = 0;
    wrapdetail::wrap_impl(text, max_width, measure,
                          [&](std::size_t, std::size_t) { ++lines; },
                          /*fast=*/false);
    return lines;
}

// Same answer, O(log W) measures per output line instead of O(W). See the
// header note on monotonicity and HANABI_VERIFY_WRAP.
template <class Measure>
inline int wrapped_line_count_fast(const std::string& text, float max_width,
                                   Measure&& measure) {
    int lines = 0;
    wrapdetail::wrap_impl(text, max_width, measure,
                          [&](std::size_t, std::size_t) { ++lines; },
                          /*fast=*/true);
    return lines;
}

// The same wrap, reported as BYTE RANGES into `text` rather than as strings.
//
// Every caller that needs the lines themselves needed them for one reason:
// to measure each one and take the widest, which is how a chat bubble hugs
// its text (afterhours_gaps.md #136). A range is enough for that, and it
// costs nothing to produce.
//
// The ranges are the lines EXACTLY: joining `text.substr(b, e - b)` over the
// spans gives what `ui::wrap_text` returns, string for string, which
// tests/unit/test_wrap_count.cpp checks against the vendored wrapper. Two
// details carry that and are easy to get wrong -- a wrapped line keeps its
// SOURCE line's leading whitespace only when it is the first one (a break
// eats the whitespace it broke at), and the last line of a source line keeps
// the source's TRAILING whitespace, which has width and would otherwise make
// a hug two spaces narrow. There is no break_long_words switch any more: the
// library breaks an over-wide word itself, so the app's second splitter and
// the callers that opted into it are gone.
template <class Measure>
inline void wrapped_line_spans(
    const std::string& text, float max_width, Measure&& measure,
    std::vector<std::pair<std::size_t, std::size_t>>& out) {
    out.clear();
    wrapdetail::wrap_impl(
        text, max_width, measure,
        [&](std::size_t b, std::size_t e) { out.emplace_back(b, e); },
        /*fast=*/true);
}

inline bool verify_wrap_enabled() {
    static const bool on = [] {
        const char* v = std::getenv("HANABI_VERIFY_WRAP");
        return v != nullptr && *v != '\0' && std::string(v) != "0";
    }();
    return on;
}

// The one callers use. `holds`, when given, receives the widths this answer
// is good for (FitInterval above), recorded off the fast counter's own
// probes. The early returns are widths the counter never probes at, so they
// are fenced explicitly: an empty text is one line everywhere, and any width
// at or below zero is one line only among widths at or below zero.
template <class Measure>
inline int wrapped_line_count(const std::string& text, float max_width,
                              Measure&& measure,
                              FitInterval* holds = nullptr) {
    int fast;
    if (holds == nullptr) {
        fast = wrapped_line_count_fast(text, max_width, measure);
    } else if (text.empty()) {
        *holds = FitInterval::everywhere();
        fast = 1;
    } else if (max_width <= 0.0f) {
        *holds = FitInterval{-std::numeric_limits<float>::infinity(),
                             std::nextafter(0.0f, 1.0f)};
        fast = 1;
    } else {
        FitInterval rec{std::nextafter(0.0f, 1.0f),
                        std::numeric_limits<float>::infinity()};
        fast = wrapped_line_count_fast(
            text, max_width, [&](const std::string& s) {
                const float advance = measure(s);
                rec.note(advance, max_width);
                return advance;
            });
        *holds = rec;
    }
    if (verify_wrap_enabled()) {
        const int ref = wrapped_line_count_linear(text, max_width, measure);
        hanabi::prof::tick(ref == fast ? "text.wrap_verified"
                                       : "text.wrap_disagree");
    }
    return fast;
}

}  // namespace hanabi::text
