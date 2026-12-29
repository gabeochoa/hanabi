#pragma once

// How a parsed diff is laid out: whitespace-only changes folded away, and
// the old and new sides paired row by row for split view.
//
// Pure, for the same reason unified_diff.h is: pairing is where a split
// view goes wrong -- one inserted line shifts every row under it if the
// two sides are simply zipped together -- and that has to be caught by a
// test, not by squinting at a screenshot. The renderers pick colours and
// column widths; which line sits beside which is decided here.
//
// Two alignments, both classic sequence alignments over one change run
// (the removals and additions between two context lines):
//
//   * Hiding whitespace re-diffs the run with whitespace stripped out of
//     the comparison. A removed line that matches an added one that way
//     comes back as context, in its new shape, carrying both line
//     numbers. Everything else stays a change, in order. This is what
//     `git diff -w` means, including its known edge: whitespace inside a
//     string literal doesn't count either.
//   * Split pairing aligns what's left by how much two lines share, so a
//     modified line sits beside its old self while a pure insertion gets
//     a blank opposite instead of dragging the rest of the run out of
//     step.
//
// Both fall back to a plain positional walk past a cell budget, the way
// the line diff in api/session_changes.h does, so a pathological patch
// can't stall a frame. The fallback still shows every line; it just
// stops trying to be clever about which lines match.

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "code_wrap.h"
#include "unified_diff.h"

namespace hanabi::diff_view {

using unified_diff::Kind;
using unified_diff::Line;

inline constexpr std::size_t kCellBudget = 262144;

// A line's content without its diff sign.
inline std::string_view content(const Line& l) {
    std::string_view v(l.text);
    if (!v.empty() && (v[0] == '+' || v[0] == '-' || v[0] == ' '))
        v.remove_prefix(1);
    return v;
}

inline std::string stripped(std::string_view v) {
    std::string out;
    out.reserve(v.size());
    for (const char c : v)
        if (c != ' ' && c != '\t' && c != '\r') out.push_back(c);
    return out;
}

// What a screen reader says for one logical line. Colour and a leading
// sign carry the direction on screen, and neither survives being read
// aloud -- VoiceOver may not even speak the punctuation -- so the
// direction becomes a word, the sign comes off, and the line number
// the patch actually knows joins it. A line with no number gets none
// invented for it: the panels that re-diff a snippet don't know where
// in the file it sat, and their gutters already refuse to guess.
//
// One heading a file, from its new side, because a card holding
// several files has to say where each one starts and "minus minus
// minus a/x" isn't that. Markers say nothing. A hunk is a heading in
// the reader's terms too, so it comes back as where the change sits
// rather than as its punctuation.
inline std::string spoken(const Line& l) {
    const auto trimmed = [](std::string_view v) {
        while (!v.empty() && (v.front() == ' ' || v.front() == '\t'))
            v.remove_prefix(1);
        while (!v.empty() &&
               (v.back() == ' ' || v.back() == '\t' || v.back() == '\r'))
            v.remove_suffix(1);
        return v;
    };
    if (l.kind == Kind::Marker) return {};
    if (l.kind == Kind::Header) {
        if (l.text.rfind("+++ ", 0) != 0) return {};
        const std::string path =
            unified_diff::strip_path_prefix(std::string_view(l.text).substr(4));
        return path == "/dev/null" ? "Deleted file" : path;
    }
    if (l.kind == Kind::Hunk) {
        const auto [oldStart, newStart] = unified_diff::hunk_starts(l.text);
        if (oldStart == 0 && newStart == 0) {
            // A panel's own range header ("@@ lines 10–12 @@"): the
            // words already say it, so only the markers come off.
            std::string_view v = trimmed(l.text);
            if (v.rfind("@@", 0) == 0) v.remove_prefix(2);
            v = trimmed(v);
            if (v.size() >= 2 && v.substr(v.size() - 2) == "@@")
                v.remove_suffix(2);
            // As written: a tool's hunk header is often a path, and
            // a path doesn't take a capital.
            return std::string(trimmed(v));
        }
        std::string out = "Hunk";
        if (oldStart > 0) out += ", old line " + std::to_string(oldStart);
        if (newStart > 0) out += ", new line " + std::to_string(newStart);
        // The function the patch named after the closing markers is
        // the most useful word in the header.
        const std::size_t close = l.text.rfind("@@");
        if (close != std::string::npos && close >= 2) {
            const std::string_view tail =
                trimmed(std::string_view(l.text).substr(close + 2));
            if (!tail.empty()) out += ": " + std::string(tail);
        }
        return out;
    }
    std::string_view code = content(l);
    while (!code.empty() &&
           (code.back() == ' ' || code.back() == '\t' || code.back() == '\r'))
        code.remove_suffix(1);
    // "\ No newline at end of file" parses as context with no number
    // on either side. Its words are the whole line.
    if (l.kind == Kind::Context && !l.text.empty() && l.text[0] == '\\')
        return std::string(trimmed(std::string_view(l.text).substr(1)));
    const std::string body =
        trimmed(code).empty() ? "blank line" : std::string(code);
    if (l.kind == Kind::Added)
        return (l.new_no > 0 ? "Added line " + std::to_string(l.new_no)
                             : std::string("Added")) +
               ": " + body;
    if (l.kind == Kind::Removed)
        return (l.old_no > 0 ? "Removed line " + std::to_string(l.old_no)
                             : std::string("Removed")) +
               ": " + body;
    if (l.new_no > 0) {
        std::string out = "Line " + std::to_string(l.new_no);
        if (l.old_no > 0 && l.old_no != l.new_no)
            out += ", was line " + std::to_string(l.old_no);
        return out + ": " + body;
    }
    if (l.old_no > 0) return "Line " + std::to_string(l.old_no) + ": " + body;
    return body;
}

struct Filtered {
    std::vector<Line> lines;
    int hidden = 0;  // whitespace-only pairs folded into context
    int additions = 0;
    int deletions = 0;
};

namespace detail {

inline bool is_change(const Line& l) {
    return l.kind == Kind::Added || l.kind == Kind::Removed;
}

// One change run split into its two sides, each in file order. A patch
// normally writes all the removals first, but nothing here needs that.
inline std::pair<std::vector<Line>, std::vector<Line>> sides(
    const std::vector<Line>& run) {
    std::vector<Line> removed, added;
    for (const Line& l : run)
        (l.kind == Kind::Removed ? removed : added).push_back(l);
    return {std::move(removed), std::move(added)};
}

}  // namespace detail

// The lines to draw, with whitespace-only changes folded into context
// when asked. Counts describe what's drawn, so a card's "+7 -5" never
// promises changes the reader can't find on screen.
inline Filtered filter(const std::vector<Line>& lines, bool hide_whitespace) {
    Filtered out;
    std::size_t at = 0;
    while (at < lines.size()) {
        if (!hide_whitespace || !detail::is_change(lines[at])) {
            out.lines.push_back(lines[at++]);
            continue;
        }
        std::size_t end = at;
        while (end < lines.size() && detail::is_change(lines[end])) ++end;
        const auto [removed, added] = detail::sides(
            std::vector<Line>(lines.begin() + static_cast<std::ptrdiff_t>(at),
                              lines.begin() + static_cast<std::ptrdiff_t>(end)));
        at = end;
        std::vector<std::string> oldKeys, newKeys;
        for (const Line& l : removed) oldKeys.push_back(stripped(content(l)));
        for (const Line& l : added) newKeys.push_back(stripped(content(l)));
        // A matched pair becomes one context line in its new shape: the
        // reader is looking at the file as it stands now, and the line
        // numbers say where it came from.
        const auto context = [&](const Line& o, const Line& n) {
            out.lines.push_back(Line{Kind::Context, " " + std::string(content(n)),
                                     o.old_no, n.new_no});
            ++out.hidden;
        };
        if (removed.size() * added.size() > kCellBudget) {
            // Past the budget, match each removal against the earliest
            // later addition that strips the same. Order still holds, so
            // nothing crosses; an unmatched line simply stays a change.
            std::size_t j = 0;
            for (std::size_t i = 0; i < removed.size(); ++i) {
                std::size_t k = j;
                while (k < added.size() && newKeys[k] != oldKeys[i]) ++k;
                if (k == added.size()) {
                    out.lines.push_back(removed[i]);
                    continue;
                }
                while (j < k) out.lines.push_back(added[j++]);
                context(removed[i], added[j++]);
            }
            while (j < added.size()) out.lines.push_back(added[j++]);
            continue;
        }
        const std::size_t w = added.size() + 1;
        std::vector<int> t((removed.size() + 1) * w, 0);
        for (std::size_t i = removed.size(); i-- > 0;)
            for (std::size_t j = added.size(); j-- > 0;)
                t[i * w + j] = oldKeys[i] == newKeys[j]
                                   ? t[(i + 1) * w + j + 1] + 1
                                   : std::max(t[(i + 1) * w + j], t[i * w + j + 1]);
        std::size_t i = 0, j = 0;
        while (i < removed.size() && j < added.size()) {
            if (oldKeys[i] == newKeys[j]) {
                context(removed[i++], added[j++]);
            } else if (t[(i + 1) * w + j] >= t[i * w + j + 1]) {
                out.lines.push_back(removed[i++]);
            } else {
                out.lines.push_back(added[j++]);
            }
        }
        while (i < removed.size()) out.lines.push_back(removed[i++]);
        while (j < added.size()) out.lines.push_back(added[j++]);
    }
    for (const Line& l : out.lines) {
        if (l.kind == Kind::Added) ++out.additions;
        if (l.kind == Kind::Removed) ++out.deletions;
    }
    return out;
}

// One split row. A full row (a file or hunk header) carries its line on
// the left and spans both columns; any other row has the old file on the
// left and the new one on the right, with a side absent where the change
// has no line there.
struct Row {
    bool full = false;
    bool has_left = false;
    bool has_right = false;
    Line left{Kind::Context, {}};
    Line right{Kind::Context, {}};
};

namespace detail {

// The words and numbers a line is made of, sorted, so two lines can be
// compared by what they share rather than by where they sit.
inline std::vector<std::string> tokens(std::string_view v) {
    std::vector<std::string> out;
    const auto word = [](unsigned char c) {
        return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') ||
               (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    };
    std::size_t i = 0;
    while (i < v.size()) {
        if (!word(static_cast<unsigned char>(v[i]))) {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < v.size() && word(static_cast<unsigned char>(v[j]))) ++j;
        out.emplace_back(v.substr(i, j - i));
        i = j;
    }
    std::sort(out.begin(), out.end());
    return out;
}

// 0-100: twice the shared tokens over the total, counting repeats. Lines
// with no words at all (a closing brace, a blank) match only when they
// strip to the same thing.
inline int similarity(const Line& a, const Line& b,
                      const std::vector<std::string>& ta,
                      const std::vector<std::string>& tb) {
    if (ta.empty() || tb.empty())
        return stripped(content(a)) == stripped(content(b)) ? 100 : 0;
    std::size_t i = 0, j = 0, shared = 0;
    while (i < ta.size() && j < tb.size()) {
        if (ta[i] == tb[j]) {
            ++shared;
            ++i;
            ++j;
        } else if (ta[i] < tb[j]) {
            ++i;
        } else {
            ++j;
        }
    }
    return static_cast<int>(200 * shared / (ta.size() + tb.size()));
}

// Pair one change run. The alignment scores a pairing by its similarity
// and charges a little for leaving a line unpaired, which is what makes
// an insertion in the middle cost one blank row instead of shifting
// every pairing under it. Lines that share almost nothing never pair:
// a deletion beside an unrelated addition reads as a rewrite of that
// line, and the patch didn't say that.
inline void pair_run(const std::vector<Line>& removed,
                     const std::vector<Line>& added, std::vector<Row>& out) {
    constexpr int kGap = -12;
    constexpr int kClosestWorthPairing = 30;
    const auto row_of = [&](const Line* l, const Line* r) {
        Row row;
        if (l) {
            row.has_left = true;
            row.left = *l;
        }
        if (r) {
            row.has_right = true;
            row.right = *r;
        }
        out.push_back(std::move(row));
    };
    if (removed.empty() || added.empty() ||
        removed.size() * added.size() > kCellBudget) {
        const std::size_t n = std::max(removed.size(), added.size());
        for (std::size_t i = 0; i < n; ++i)
            row_of(i < removed.size() ? &removed[i] : nullptr,
                   i < added.size() ? &added[i] : nullptr);
        return;
    }
    std::vector<std::vector<std::string>> oldTokens, newTokens;
    for (const Line& l : removed) oldTokens.push_back(tokens(content(l)));
    for (const Line& l : added) newTokens.push_back(tokens(content(l)));
    std::vector<int> sim(removed.size() * added.size(), 0);
    for (std::size_t i = 0; i < removed.size(); ++i)
        for (std::size_t j = 0; j < added.size(); ++j)
            sim[i * added.size() + j] =
                similarity(removed[i], added[j], oldTokens[i], newTokens[j]);
    const std::size_t w = added.size() + 1;
    std::vector<int> t((removed.size() + 1) * w, 0);
    for (std::size_t i = removed.size(); i-- > 0;)
        t[i * w + added.size()] = t[(i + 1) * w + added.size()] + kGap;
    for (std::size_t j = added.size(); j-- > 0;)
        t[removed.size() * w + j] = t[removed.size() * w + j + 1] + kGap;
    const auto paired = [&](std::size_t i, std::size_t j) {
        const int s = sim[i * added.size() + j];
        return s >= kClosestWorthPairing ? s - 20 : -1000000;
    };
    for (std::size_t i = removed.size(); i-- > 0;)
        for (std::size_t j = added.size(); j-- > 0;)
            t[i * w + j] = std::max({paired(i, j) + t[(i + 1) * w + j + 1],
                                     kGap + t[(i + 1) * w + j],
                                     kGap + t[i * w + j + 1]});
    std::size_t i = 0, j = 0;
    while (i < removed.size() && j < added.size()) {
        if (t[i * w + j] == paired(i, j) + t[(i + 1) * w + j + 1]) {
            row_of(&removed[i++], &added[j++]);
        } else if (t[i * w + j] == kGap + t[(i + 1) * w + j]) {
            row_of(&removed[i++], nullptr);
        } else {
            row_of(nullptr, &added[j++]);
        }
    }
    while (i < removed.size()) row_of(&removed[i++], nullptr);
    while (j < added.size()) row_of(nullptr, &added[j++]);
}

}  // namespace detail

inline std::vector<Row> pair(const std::vector<Line>& lines) {
    std::vector<Row> out;
    std::size_t at = 0;
    while (at < lines.size()) {
        const Line& l = lines[at];
        if (detail::is_change(l)) {
            std::size_t end = at;
            while (end < lines.size() && detail::is_change(lines[end])) ++end;
            const auto [removed, added] = detail::sides(std::vector<Line>(
                lines.begin() + static_cast<std::ptrdiff_t>(at),
                lines.begin() + static_cast<std::ptrdiff_t>(end)));
            detail::pair_run(removed, added, out);
            at = end;
        } else if (l.kind == Kind::Context) {
            out.push_back(Row{false, true, true, l, l});
            ++at;
        } else {
            out.push_back(Row{true, true, false, l, {Kind::Context, {}}});
            ++at;
        }
    }
    return out;
}

// A row as drawn, one text line high. A paired row whose sides wrap to
// different heights becomes as many of these as the taller side needs,
// with the shorter side blank underneath -- the two sides of the NEXT
// change still start together, which is the whole point of the layout.
struct Cell {
    bool present = false;
    Kind kind = Kind::Context;
    std::string text;
    int number = 0;  // 0 on a wrapped continuation and a blank side
    bool first = false;
    // The whole logical line as a screen reader says it, on the first
    // piece only. A wrapped continuation carrying its own would read
    // one addition as three, and a context line split view draws on
    // both sides would be heard twice, so the right-hand copy of one
    // stays silent too.
    std::string spoken;
};
struct VisualRow {
    bool full = false;
    Cell left;
    Cell right;
};

// `cols` counts the code itself; gutters are the renderer's business.
// The sign stays in the text, so a row still says which way it went when
// the colours don't reach the reader.
inline std::vector<VisualRow> visual_split(const std::vector<Line>& lines,
                                           std::size_t side_cols,
                                           std::size_t full_cols, bool wrap) {
    std::vector<VisualRow> out;
    const auto pieces = [&](const std::string& text, std::size_t cols) {
        return wrap ? code_wrap::wrap(text, std::max<std::size_t>(cols, 1))
                    : std::vector<std::string>{text};
    };
    for (const Row& row : pair(lines)) {
        if (row.full) {
            bool first = true;
            for (const std::string& piece : pieces(row.left.text, full_cols)) {
                out.push_back(VisualRow{
                    true,
                    Cell{true, row.left.kind, piece, 0, first,
                         first ? spoken(row.left) : std::string()},
                    Cell{}});
                first = false;
            }
            continue;
        }
        const auto left = row.has_left ? pieces(row.left.text, side_cols)
                                       : std::vector<std::string>{};
        const auto right = row.has_right ? pieces(row.right.text, side_cols)
                                         : std::vector<std::string>{};
        const std::size_t n = std::max<std::size_t>({left.size(), right.size(), 1});
        for (std::size_t i = 0; i < n; ++i) {
            VisualRow v;
            // A side that's there keeps its band for the row's whole
            // height, blank under its last wrapped piece included; a
            // side with no line at all stays bare, so an insertion and a
            // short modification don't look alike.
            if (row.has_left)
                v.left = Cell{true, row.left.kind,
                              i < left.size() ? left[i] : std::string(),
                              i == 0 ? row.left.old_no : 0, i == 0,
                              i == 0 ? spoken(row.left) : std::string()};
            if (row.has_right)
                v.right = Cell{
                    true, row.right.kind,
                    i < right.size() ? right[i] : std::string(),
                    i == 0 ? row.right.new_no : 0, i == 0,
                    i == 0 && row.right.kind != Kind::Context
                        ? spoken(row.right)
                        : std::string()};
            out.push_back(std::move(v));
        }
    }
    return out;
}

}  // namespace hanabi::diff_view
