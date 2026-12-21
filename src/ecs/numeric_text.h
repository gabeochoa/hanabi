#pragma once

// Digits in the code face, words in chrome.
//
// The library has no tabular-digit feature to ask the chrome face for, and
// a span can't carry a face (afterhours_gaps.md #659), so a mixed line is
// a row of measured labels. Only number tokens switch faces: a timestamp
// or "2 sub-agents" shouldn't turn into code wholesale. A token starts
// with a digit and may carry its decimal, clock colon, percent and compact
// unit, which keeps 9.9k and 3:04 from changing faces halfway through.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

#include "../ui/transcript_metrics.h"
#include "ui_imports.h"

namespace ecs::numeric_text {

struct Run {
    std::string text;
    bool number = false;
};

inline std::vector<Run> split(const std::string& text) {
    std::vector<Run> runs;
    const auto digit = [](char c) {
        return std::isdigit(static_cast<unsigned char>(c)) != 0;
    };
    std::size_t at = 0;
    while (at < text.size()) {
        const bool number = digit(text[at]);
        std::size_t end = at + 1;
        if (number) {
            while (end < text.size()) {
                const char c = text[end];
                if (digit(c)) {
                    ++end;
                    continue;
                }
                if ((c == '.' || c == ':' || c == ',') && end + 1 < text.size() &&
                    digit(text[end + 1])) {
                    end += 2;
                    continue;
                }
                break;
            }
            if (end < text.size() &&
                (text[end] == 'k' || text[end] == 'M' || text[end] == '%' ||
                 text[end] == 's' || text[end] == 'm' || text[end] == 'h' ||
                 text[end] == 'd')) {
                // A unit only where the word ends there. "3 messages" is a
                // count and a word, not a three-metre message.
                const std::size_t after = end + 1;
                if (after == text.size() ||
                    !std::isalpha(static_cast<unsigned char>(text[after])))
                    ++end;
            }
        } else {
            while (end < text.size() && !digit(text[end])) ++end;
        }
        runs.push_back({text.substr(at, end - at), number});
        at = end;
    }
    return runs;
}

inline float run_px(bool number, float pt, bool zoomed) {
    if (number)
        return zoomed ? theme::type::mono_points(pt)
                      : theme::type::mono_chrome_points(pt);
    return zoomed ? theme::type::text_points(pt) : theme::type::chrome_points(pt);
}
inline float width(const std::string& text, float pt, bool zoomed = false,
                   afterhours::colors::FontWeight weight =
                       afterhours::colors::FontWeight::Regular) {
    float total = 0.0f;
    for (const Run& run : split(text))
        total += run.number
                     ? theme::text_px_mono(run.text, run_px(true, pt, zoomed), weight)
                     : theme::text_px(run.text, run_px(false, pt, zoomed), weight);
    return total;
}

// Add the runs to a row the caller has sized. `maxW` ellipsizes words
// before numbers where it can; a line that's all number simply clips at
// the caller's box, as the one label it replaces did.
inline void render(UIContext<InputAction>& ctx, Entity& parent,
                   const std::string& text, float height, theme::Color ink,
                   float pt, bool zoomed = false,
                   afterhours::colors::FontWeight weight =
                       afterhours::colors::FontWeight::Regular,
                   float maxW = 0.0f, bool halo = false, int layer = -1) {
    const std::vector<Run> runs = split(text);
    std::vector<float> widths;
    float total = 0.0f;
    for (const Run& run : runs) {
        widths.push_back(std::ceil(
            run.number ? theme::text_px_mono(run.text, run_px(true, pt, zoomed), weight)
                       : theme::text_px(run.text, run_px(false, pt, zoomed), weight)));
        total += widths.back();
    }
    if (maxW > 0.0f && total > maxW) {
        float over = total - maxW;
        for (std::size_t i = runs.size(); i-- > 0 && over > 0.0f;) {
            if (runs[i].number) continue;
            const float cut = std::min(over, std::max(0.0f, widths[i] - 1.0f));
            widths[i] -= cut;
            over -= cut;
        }
        for (std::size_t i = runs.size(); i-- > 0 && over > 0.0f;) {
            const float cut = std::min(over, widths[i]);
            widths[i] -= cut;
            over -= cut;
        }
    }
    for (std::size_t i = 0; i < runs.size(); ++i) {
        if (widths[i] <= 0.0f) continue;
        ComponentConfig cfg = ComponentConfig{}
                                  .with_label(runs[i].text)
                                  .with_size(ComponentSize{pixels(widths[i]), pixels(height)})
                                  .with_text_inset(0.0f, 0.0f)
                                  .with_transparent_bg()
                                  .with_custom_text_color(ink)
                                  .with_font_weight(weight)
                                  .with_alignment(TextAlignment::Left)
                                  .with_text_overflow(maxW > 0.0f && !runs[i].number
                                                          ? TextOverflow::Ellipsis
                                                          : TextOverflow::Clip)
                                  .with_roundness(0.0f)
                                  .with_debug_name(runs[i].number ? "numeric_run"
                                                                  : "word_run");
        if (runs[i].number)
            cfg.with_font("mono", run_px(true, pt, zoomed));
        else
            cfg.with_font_size(run_px(false, pt, zoomed));
        if (layer >= 0) cfg.with_render_layer(layer);
        if (halo)
            cfg.with_text_shadow(afterhours::ui::TextShadow::blurred(
                theme::canvas(), hanabi::transcript::kHaloRadius, 0.0f, 0.0f));
        div(ctx, mk(parent, static_cast<afterhours::EntityID>(i + 1)), cfg);
    }
}

}  // namespace ecs::numeric_text
