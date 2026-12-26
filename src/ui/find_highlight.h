#pragma once

// ---------------------------------------------------------------------------
// Match highlighting for find-in-conversation.
//
// Painting a highlight behind a run of text means knowing where that run
// LANDED — which line the renderer wrapped it onto and how far along that line
// it starts. The app does not lay the text out; afterhours does, inside
// draw_text_in_rect. There is no "where is byte N of this label on screen"
// query, so the only way to answer it is to redo the layout the renderer just
// did, with the same inputs, and hope the two agree (afterhours_gaps.md #51).
//
// That is what this does. It is not a re-implementation: it calls afterhours'
// OWN wrapping primitive (ui::detail::wrap_ranges) with its own measure
// function, so the break decisions are identical by construction rather than by
// imitation. The remaining agreement is arithmetic copied from rendering.h:
//
//   max_width  = rect.width - 10        (the soft-wrap inset)
//   line_h     = measure("Ag")          (the wrapped-line pitch)
//   block y    = rect.y + max(0, (rect.height - line_h * lines) / 2)
//                                       (wrapped blocks are vertically centred)
//   text x     = rect.x + 5             (the left text margin)
//
// Every one of those is a constant read out of the renderer, and every one of
// them is a thing that can change on the other side of a version bump without
// this file knowing. See the gap entry for the API that would make it stop
// being a copy.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include <afterhours/src/plugins/ui/text_selection.h>
#include <afterhours/src/plugins/window_manager.h>
#include "../util/prof.h"
#include "../util/textscan.h"
#include "emoji_clusters.h"
#include "md_spans.h"
#include "run_text.h"
#include "theme.h"

namespace hanabi::find_highlight {

// The renderer's constants, named rather than sprinkled.
inline constexpr float kWrapInset = 10.0f;  // rect.width - this = wrap width
inline constexpr float kTextMarginX = 5.0f;
inline constexpr float kVPad = 1.0f;  // trims the band off the line box

using textscan::occurrences;

// The window's height in the space drawn rects live in. Custom draws hang
// off a host that can stand thousands of lines tall -- a find band per
// match, an underline per link, a dash every few points -- and the
// renderer's entity cull can't help inside one. Anything wholly outside
// the window is skipped, so a tall block costs what its visible part does.
inline float window_h() {
    if (auto* pcr = afterhours::EntityHelper::get_singleton_cmp<
            afterhours::window_manager::ProvidesCurrentResolution>())
        return static_cast<float>(pcr->current_resolution.height);
    return 10000.0f;
}
inline bool on_window(float y, float h) {
    return y + h >= -8.0f && y <= window_h() + 8.0f;
}

// Where wrapped line `i` of `n` sits inside `rect`.
//
// Two layouts reach here. The renderer's own: one label holds the block and
// packs its lines `lineH` apart, centred in the rect (the arithmetic above).
// And the spaced one: with Line spacing over 100% the transcript draws a
// multi-line block one label per wrapped line, each `box` tall with `gap`
// between them, starting `top` below the rect's top (afterhours has no
// leading on a label, afterhours_gaps.md #606). Each of those labels centres
// its single line in its own box. `Leading{}` is the renderer's layout.
struct Leading {
    float box = 0.0f;
    float gap = 0.0f;
    float top = 0.0f;
    [[nodiscard]] bool spaced() const { return box > 0.0f; }
};

inline float line_y(RectangleType rect, float lineH, size_t n, size_t i,
                    const Leading& lead) {
    if (lead.spaced())
        return rect.y + lead.top + static_cast<float>(i) * (lead.box + lead.gap) +
               std::max(0.0f, (lead.box - lineH) * 0.5f);
    const float blockH = lineH * static_cast<float>(n);
    return rect.y + std::max(0.0f, (rect.height - blockH) * 0.5f) +
           lineH * static_cast<float>(i);
}

// The wrapped line a y lands on, clamped to the block.
inline size_t line_at(RectangleType rect, float lineH, size_t n, float py,
                      const Leading& lead) {
    if (n == 0) return 0;
    float row = 0.0f;
    if (lead.spaced()) {
        row = std::floor((py - rect.y - lead.top) / (lead.box + lead.gap));
    } else {
        const float y0 = line_y(rect, lineH, n, 0, lead);
        row = std::floor((py - y0) / lineH);
    }
    if (row < 0.0f) return 0;
    if (row >= static_cast<float>(n)) return n - 1;
    return static_cast<size_t>(row);
}

// How many bands were painted since the last read.
//
// This is NOT the find bar's tally and must not be read as it. The tally is
// every paintable match in the thread; a band is painted only for a message
// the virtualization window actually built, so `bands <= tally`, with equality
// only when the whole thread fits the window. The rule that does hold is the
// one on the other side: nothing is counted that this could not paint if the
// message were on screen — same rows, same normalization, same exclusions
// (tests/ui/find_counts_only_what_it_could_paint.e2e), and the tally holds
// still while the bands come and go under a scroll
// (tests/ui/find_counts_the_thread_not_the_window.e2e).
//
// The scripted harness cannot see pixels — a band is drawn, never registered
// as text. Counting them here is the only way a test can hold the painting and
// the count against each other rather than against two readings of the same
// code.
inline int& band_count() {
    static int n = 0;
    return n;
}
inline int take_band_count() {
    const int n = band_count();
    band_count() = 0;
    return n;
}

// Paint a band in `band` behind every occurrence of `query` in `text`, as that
// text is laid out inside `rect` at `fontPx`, and add each one to `tally`. A
// no-op when the query is empty or the font manager is not up yet.
//
// The geometry lives here ONCE and takes its tally as a parameter, because a
// second caller appeared (the sidebar's search snippets) and the two must not
// share a counter: find's band count is asserted against find's own painting
// (tests/ui/find_counts_only_what_it_could_paint.e2e), and a band painted
// somewhere else entirely landing in that count would break the one reading
// that can corroborate the tally at all. Copying the arithmetic instead would
// have been worse — it is a transcription of the renderer's private constants
// (gap #51), and two transcriptions rot independently.
inline void paint_bands(RectangleType rect, const std::string& text,
                        const std::string& query, float fontPx,
                        theme::Color band, int& tally,
                        const std::vector<size_t>* cached = nullptr,
                        const Leading& lead = {},
                        std::span<const run_text::Run> runs = {},
                        float pinnedLineH = 0.0f,
                        bool emojiBoxes = false) {
    if (query.empty() || text.empty() || rect.width <= 0.0f) return;
    std::vector<size_t> scanned;
    if (cached == nullptr) scanned = occurrences(text, query);
    const std::vector<size_t>& found = cached == nullptr ? scanned : *cached;
    if (found.empty()) return;
    hanabi::prof::Scope _ppaint("find.paint");
    auto* fm = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    if (fm == nullptr) return;

    const afterhours::Font font = fm->get_active_font();
    constexpr float kSpacing = 1.0f;  // 1 + letter_spacing, and body text has none
    const auto plain = [&](std::string_view s) {
        return hanabi::md::advance_with_globes(s, fontPx, [&](std::string_view v) {
            // The backend wants a C string. Ordinary label text fits on
            // the stack; copying it twice per candidate, as this did, was
            // most of a search frame's remaining Hanabi traffic.
            char stack[512];
            std::string heap;
            const char* c = nullptr;
            if (v.size() < sizeof stack) {
                std::memcpy(stack, v.data(), v.size());
                stack[v.size()] = '\0';
                c = stack;
            } else {
                heap = v;
                c = heap.c_str();
            }
            return hanabi::atlas::check(
                v, fontPx,
                afterhours::measure_text(font, c, fontPx, kSpacing).x);
        });
    };
    // A chrome title's emoji are one-em pictures, where a transcript's
    // are still replacement marks in the text itself. The caller says
    // which label it painted, because pricing both the same way would
    // slide a band off its word on one surface or the other.
    const auto measure = [&](std::string_view s) {
        return emojiBoxes ? hanabi::emoji::advance(s, fontPx, plain)
                          : plain(s);
    };

    const float maxW = rect.width - kWrapInset;
    if (maxW <= 0.0f) return;
    // Runs when the caller has them: a paragraph with code in it breaks
    // where the mono identifiers put the break, and plain text in the active
    // face is a different paragraph. Either way the wrapper hands back byte
    // ranges, so no line is copied out of the text it came from.
    struct Range { size_t begin, end; };
    std::vector<Range> lines;
    if (!runs.empty()) {
        for (const auto line : run_text::wrap(text, runs, maxW, fontPx))
            lines.push_back({line.begin, line.end});
    } else {
        for (const auto& line : afterhours::ui::detail::wrap_ranges(
                 text, maxW, [&](size_t b, size_t e) {
                     return measure(std::string_view(text).substr(b, e - b));
                 }))
            lines.push_back({line.begin, line.end});
    }
    const float lineH = pinnedLineH > 0.0f
                            ? pinnedLineH
                            : afterhours::measure_text(font, "Ag", fontPx, kSpacing).y;

    // Match over the WHOLE line, then place the hit on the wrapped ones.
    //
    // Searching each wrapped line separately is what a straddling multi-word
    // query falls through: the wrapper consumes the whitespace at a break, so
    // "6 failures" broken across two rendered lines is in neither of them,
    // while collect_matches — which scans the logical line — counts it. That
    // is a match no scroll can ever bring under a band, and it breaks the one
    // rule the tally rests on (docs/SEARCH.md S12). The ranges say where each
    // line came from directly; this used to reconstruct that mapping by
    // searching the text for copies of its own lines.
    for (size_t off : found) {
        const size_t end = off + query.size();
        // One tally per MATCH, one rectangle per line it lands on. A hit
        // across a break is one match the reader can see, drawn in two
        // pieces — counting it twice would make the audit disagree with the
        // find bar for a reason that is not a defect.
        bool counted = false;
        for (size_t i = 0; i < lines.size(); ++i) {
            const size_t lo = lines[i].begin;
            const size_t hi = lines[i].end;
            if (hi <= off || lo >= end) continue;
            const size_t a = off > lo ? off - lo : 0;
            const size_t b = (end < hi ? end : hi) - lo;
            if (b <= a) continue;
            const float before =
                runs.empty() ? measure(std::string_view(text).substr(lo, a))
                             : run_text::measure_range(runs, lo, lo + a, fontPx);
            const float x0 = rect.x + kTextMarginX + before;
            const float w = runs.empty()
                                ? measure(std::string_view(text).substr(lo + a, b - a))
                                : run_text::measure_range(runs, lo + a, lo + b, fontPx);
            if (w <= 0.0f) continue;
            // A one-line ellipsized label (a search snippet) shows only
            // its first wrapped line; bands for the rest floated below it
            // as blank pills. Nothing outside the rect was ever drawn as
            // text, so nothing outside it gets a band or a tally.
            const float bandY = line_y(rect, lineH, lines.size(), i, lead);
            if (bandY + lineH > rect.y + rect.height + kVPad ||
                x0 >= rect.x + rect.width)
                continue;
            if (!counted) {
                ++tally;
                counted = true;
            }
            const float by = bandY + kVPad;
            if (on_window(by, lineH))
                afterhours::draw_rectangle_rounded(
                    RectangleType{x0, by, w, lineH - kVPad * 2.0f}, 0.25f, 6,
                    band);
        }
    }
}

// Find's own bands: the find colour, counted into find's tally.
inline void draw(RectangleType rect, const std::string& text,
                 const std::string& query, float fontPx,
                 const std::vector<size_t>* cached = nullptr,
                 const Leading& lead = {},
                 std::span<const run_text::Run> runs = {},
                 float pinnedLineH = 0.0f) {
    paint_bands(rect, text, query, fontPx,
                theme::over(theme::find_match(), theme::panel_bg()),
                band_count(), cached, lead, runs, pinnedLineH);
}

}  // namespace hanabi::find_highlight
