#pragma once

// Text runs that carry a face and a size, and the layout they wrap by.
//
// The library's span has a colour and a weight, and its styled draw resolves
// only the weight against the label's one base face, so a line can't hold two
// faces however it's spelled (afterhours_gaps.md #659). A Run here is a span
// with the face and pixel height already resolved, which is the whole of what
// was missing: inline code takes the code face at the surrounding prose size,
// emphasis takes the real italic, and everything else stays in the prose face
// it was already in.
//
// The wrap is the library's own wrap_ranges, handed a measure that prices a
// byte range run by run in each run's own face. That's the point of doing it
// this way rather than writing a wrapper: the break decisions are the
// renderer's, including hard newlines and a word wider than the column
// breaking between graphemes, and only the ruler is Hanabi's. Measure, draw,
// find bands, selection and link rects all read this one layout, because a
// paragraph measured in prose and drawn with mono identifiers in it clips its
// last line, and a band re-derived from plain text drifted a word away from
// its match even before code had a face of its own.

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <afterhours/src/plugins/ui/text_measure.h>
#include <afterhours/src/plugins/ui/text_selection.h>
#include "font_system.h"
#include "md_spans.h"

namespace hanabi::run_text {

struct Run {
    std::string text;
    afterhours::Color color{};
    afterhours::colors::FontWeight weight =
        afterhours::colors::FontWeight::Regular;
    std::optional<afterhours::ui::InlineObject> object;
    // A registered base a weight can resolve against, never empty once a run
    // is resolved: prose names its own face, code names "mono", emphasis the
    // italic beside the prose face where the machine has one.
    std::string face;
    float px = 0.0f;
};

inline const char* kCodeFace = "mono";

// Resolving or slicing a line makes a handful of runs, and the frame does
// it for every styled line it draws. Inline storage keeps that ordinary
// case off the heap; readers take a span, so the copies a line's draw
// state keeps can stay ordinary vectors with reused capacity.
using Runs = SmallVector<Run, 8>;

// Resolve a parse into runs. `prose_face` may be empty, which means the app
// face; `prose_px` is the size the prose draws at and `code_px` the code
// face's own size for the same points, since the two faces don't share a
// point scale and handing mono the prose number draws it small.
inline Runs resolve(const md::Spans& parse,
                                const std::string& prose_face,
                                float prose_px, float code_px) {
    Runs out;
    const std::string base =
        prose_face.empty()
            ? std::string(afterhours::ui::UIComponent::DEFAULT_FONT)
            : prose_face;
    // Asked once per line rather than per run: it walks the font registry.
    std::optional<std::string> italic;
    for (std::size_t i = 0; i < parse.spans.size(); ++i) {
        const auto& sp = parse.spans[i];
        const md::RunStyle style =
            i < parse.styles.size() ? parse.styles[i] : md::RunStyle{};
        Run run;
        run.text = sp.text;
        run.color = sp.color;
        run.weight = sp.weight;
        run.object = sp.object;
        run.face = base;
        run.px = prose_px;
        if (style.code && !sp.object) {
            run.face = kCodeFace;
            run.px = code_px;
        } else if (style.italic && !sp.object) {
            if (!italic) italic = fonts::italic_face(prose_face);
            // No italic file is an honest upright, not a sheared glyph.
            if (!italic->empty()) run.face = *italic;
        }
        out.push_back(std::move(run));
    }
    return out;
}

// One run over plain text, for the surfaces that never had markdown in them.
inline Runs plain(const std::string& text, float px,
                              const std::string& face = {}) {
    if (text.empty()) return {};
    Run run;
    run.text = text;
    run.face = face.empty()
                   ? std::string(afterhours::ui::UIComponent::DEFAULT_FONT)
                   : face;
    run.px = px;
    Runs out;
    out.push_back(std::move(run));
    return out;
}

inline std::size_t total_bytes(std::span<const Run> runs) {
    std::size_t n = 0;
    for (const Run& r : runs) n += r.text.size();
    return n;
}

// A run's own advance. Weights resolve against the run's face, so bold code
// is the code face's bold and bold inside emphasis stays slanted.
inline float advance_of(const Run& run, std::size_t begin, std::size_t end,
                        float em_px) {
    if (end <= begin) return 0.0f;
    if (run.object) return run.object->width_em * em_px;
    auto* fm = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::FontManager>();
    const std::string name =
        fm != nullptr ? fm->resolve_weighted(run.face, run.weight) : run.face;
    return afterhours::ui::measure_text_line(
               run.text.substr(begin, end - begin), name, run.px)
        .x;
}

// The advance of a byte range of the joined text. An inline object touched
// by the range pays for its whole box, the way the library prices it, so a
// link's globe can't be half kept by a wrap.
inline float measure_range(std::span<const Run> runs, std::size_t begin,
                           std::size_t end, float em_px) {
    if (end <= begin) return 0.0f;
    float total = 0.0f;
    std::size_t at = 0;
    for (const Run& run : runs) {
        const std::size_t next = at + run.text.size();
        if (next > begin && at < end)
            total += advance_of(run, begin > at ? begin - at : 0,
                                std::min(end, next) - at, em_px);
        at = next;
        if (at >= end) break;
    }
    return total;
}

inline float advance(std::span<const Run> runs, float em_px) {
    return measure_range(runs, 0, total_bytes(runs), em_px);
}

struct Line {
    std::size_t begin = 0;
    std::size_t end = 0;
};

// The library's greedy wrapper over these runs. `text` is the joined visible
// text the caller already holds, so nothing here rebuilds it.
inline std::vector<Line> wrap(const std::string& text,
                              std::span<const Run> runs, float max_width,
                              float em_px) {
    std::vector<Line> out;
    if (runs.empty()) {
        out.push_back(Line{0, text.size()});
        return out;
    }
    if (max_width <= 0.0f) {
        out.push_back(Line{0, text.size()});
        return out;
    }
    for (const auto& range : afterhours::ui::detail::wrap_ranges(
             text, max_width, [&](std::size_t b, std::size_t e) {
                 return measure_range(runs, b, e, em_px);
             }))
        out.push_back(Line{range.begin, range.end});
    if (out.empty()) out.push_back(Line{0, text.size()});
    return out;
}

// The runs a line holds, cut by byte range. A run a break fell inside comes
// back as its piece of this line, face and all.
inline Runs slice(std::span<const Run> runs, Line line) {
    Runs out;
    std::size_t at = 0;
    for (const Run& run : runs) {
        const std::size_t next = at + run.text.size();
        if (next > line.begin && at < line.end) {
            const std::size_t b = line.begin > at ? line.begin - at : 0;
            const std::size_t e = std::min(line.end, next) - at;
            if (e > b) {
                Run piece = run;
                piece.text = run.text.substr(b, e - b);
                out.push_back(std::move(piece));
            }
        }
        at = next;
        if (at >= line.end) break;
    }
    return out;
}

}  // namespace hanabi::run_text
