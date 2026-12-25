#pragma once

// Inline markdown as styled runs: real weight for bold, a link's label
// instead of its address, and a face and a slant beside every run.
//
// The library's TextSpan carries text, colour, weight and an inline object,
// and nothing beside those names a font or an oblique (afterhours_gaps.md
// #659). Hanabi used to accept that ceiling, which meant every identifier in
// every reply drew in the prose face and italics didn't lean. The runs here
// therefore carry one fact the library can't: RunStyle, parallel to the
// spans, saying whether a run is code or slanted. ui/run_text.h resolves
// that to a real face and size and the transcript's own line host draws it,
// because a label names one base face however many spans it holds.

#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include <afterhours/src/plugins/ui/ui_core_components.h>
#include "../util/small_vector.h"

namespace hanabi::md {

// The globe before a web link, as an inline object: a priced box, so it
// wraps with the first word of its label instead of floating at the end
// of the line above. The width is in the label's font size, the way the
// library prices inline objects, and it carries the small gap before the
// words. ui/link_globe.h draws it.
inline constexpr const char* kLinkGlobeKey = "hanabi:link-globe";
inline constexpr float kLinkGlobeWidthEm = 1.18f;

// Advance of text that may hold globes, for the paths that re-derive a
// layout from plain text (underlines, selection, line counts). The
// placeholder character has whatever width a face gives a missing glyph,
// which is nobody's answer; the box is.
template <typename Measure>
inline float advance_with_globes(std::string_view text, float font_px,
                                 Measure&& measure) {
    const std::string_view box = afterhours::ui::kInlineObjectText;
    float total = 0.0f;
    std::size_t at = 0;
    while (true) {
        const std::size_t hit = text.find(box, at);
        if (hit == std::string_view::npos) {
            if (at < text.size()) total += measure(text.substr(at));
            return total;
        }
        if (hit > at) total += measure(text.substr(at, hit - at));
        total += kLinkGlobeWidthEm * font_px;
        at = hit + box.size();
    }
}

struct Palette {
    afterhours::Color base;
    afterhours::Color code;
    afterhours::Color strong;
    afterhours::Color link{};
};

// A link in the visible text: where its label sits, and where it goes.
struct InlineLink {
    std::size_t off = 0;
    std::size_t len = 0;
    std::string url;
};

// What a run is, beyond its colour and weight. Code wins over slant: an
// identifier inside emphasis is still an identifier, and the code faces
// this app can load don't all have an italic to lean it with.
struct RunStyle {
    bool code = false;
    bool italic = false;
    bool operator==(const RunStyle&) const = default;
};

struct Spans {
    std::string visible;
    // A line's runs live inline at ordinary sizes. Reserving twelve heap
    // slots and twelve styles for every visible line cost two allocations
    // a line before the parser found a single mark; a flat body with more
    // runs spills to a vector, as it should.
    SmallVector<afterhours::ui::TextSpan, 8> spans;
    // Parallel to spans, always the same length. Anything that splits or
    // re-orders the spans has to carry this with them, or a code run that a
    // link happened to cross would come back as prose.
    SmallVector<RunStyle, 8> styles;
    SmallVector<InlineLink, 2> links;
    // The one heap copy the library's config really needs, made only
    // where a label draws the spans rather than on every parse.
    [[nodiscard]] std::vector<afterhours::ui::TextSpan> styled() const {
        return {spans.begin(), spans.end()};
    }
    [[nodiscard]] bool needs_line_host() const {
        for (const RunStyle style : styles)
            if (style.code || style.italic) return true;
        return false;
    }
};

namespace detail {

inline bool same_color(const afterhours::Color& a, const afterhours::Color& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

inline void push_run(Spans& out, std::string_view run,
                     const afterhours::Color& color,
                     afterhours::colors::FontWeight weight =
                         afterhours::colors::FontWeight::Regular,
                     RunStyle style = {}) {
    if (run.empty()) return;
    out.visible.append(run);
    if (!out.spans.empty() && same_color(out.spans.back().color, color) &&
        out.spans.back().weight == weight && !out.spans.back().object &&
        out.styles.back() == style)
        out.spans.back().text.append(run);
    else {
        afterhours::ui::TextSpan span{.text = std::string(run), .color = color};
        span.weight = weight;
        out.spans.push_back(std::move(span));
        out.styles.push_back(style);
    }
}

inline bool word_char(std::string_view s, std::size_t i) {
    return i < s.size() &&
           (std::isalnum(static_cast<unsigned char>(s[i])) != 0 ||
            static_cast<unsigned char>(s[i]) >= 0x80);
}

// How far a bare address runs. Trailing sentence punctuation isn't part of
// it, and a closing bracket only counts when the address opened one.
inline std::size_t url_end(std::string_view s, std::size_t at) {
    std::size_t end = at;
    while (end < s.size() && s[end] != ' ' && s[end] != '\t' &&
           s[end] != '<' && s[end] != '>' && s[end] != '"' && s[end] != '`')
        ++end;
    while (end > at) {
        const char c = s[end - 1];
        if (c == '.' || c == ',' || c == ';' || c == ':' || c == '!' ||
            c == '?') {
            --end;
            continue;
        }
        if (c == ')' || c == ']') {
            const char open = c == ')' ? '(' : '[';
            std::size_t opens = 0, closes = 0;
            for (std::size_t i = at; i < end; ++i) {
                if (s[i] == open) ++opens;
                if (s[i] == c) ++closes;
            }
            if (closes > opens) {
                --end;
                continue;
            }
        }
        break;
    }
    return end;
}

inline bool web_url(std::string_view url) {
    return (url.starts_with("https://") && url.size() > 8) ||
           (url.starts_with("http://") && url.size() > 7);
}

}  // namespace detail

inline Spans inline_spans(std::string_view line, const Palette& palette) {
    using Weight = afterhours::colors::FontWeight;
    const afterhours::Color linkInk =
        palette.link.a == 0 ? palette.code : palette.link;
    Spans out;
    out.visible.reserve(line.size());
    const std::size_t n = line.size();
    std::size_t i = 0;
    const auto push_link = [&](std::string_view label, std::string_view url) {
        // Every web link carries its globe, named or bare. No space after
        // it: the box holds the gap, and a space would let the wrapper
        // strand the globe at the end of a line. The link's own range
        // starts at the words, so the underline doesn't run under the
        // disc.
        out.visible += afterhours::ui::kInlineObjectText;
        {
            afterhours::ui::TextSpan span{
                .text = afterhours::ui::kInlineObjectText,
                .color = afterhours::Color{255, 255, 255, 255}};
            span.object = afterhours::ui::InlineObject{
                kLinkGlobeKey, kLinkGlobeWidthEm, ""};
            out.spans.push_back(std::move(span));
            out.styles.push_back(RunStyle{});
        }
        const std::size_t off = out.visible.size();
        detail::push_run(out, label, linkInk);
        out.links.push_back(InlineLink{off, label.size(), std::string(url)});
    };
    while (i < n) {
        // A bare address, wherever a word starts.
        if ((i == 0 || line[i - 1] == ' ' || line[i - 1] == '(') &&
            (line.compare(i, 8, "https://") == 0 ||
             line.compare(i, 7, "http://") == 0)) {
            const std::size_t end = detail::url_end(line, i);
            if (detail::web_url(line.substr(i, end - i))) {
                push_link(line.substr(i, end - i), line.substr(i, end - i));
                i = end;
                continue;
            }
        }
        std::size_t mark = line.find_first_of("`*_[", i);
        const std::size_t web = line.find("http", i);
        if (web != std::string_view::npos && (mark == std::string_view::npos || web < mark))
            mark = web;
        if (mark == std::string_view::npos) {
            detail::push_run(out, line.substr(i), palette.base);
            break;
        }
        if (mark > i) {
            detail::push_run(out, line.substr(i, mark - i), palette.base);
            i = mark;
            continue;
        }
        if (line.compare(i, 4, "http") == 0 &&
            line.find_first_of("`*_[", i) != i) {
            detail::push_run(out, line.substr(i, 1), palette.base);
            ++i;
            continue;
        }

        if (line[i] == '[') {
            const std::size_t close = line.find("](", i + 1);
            if (close != std::string_view::npos && close > i + 1) {
                const std::size_t urlAt = close + 2;
                const std::size_t end = line.find(')', urlAt);
                if (end != std::string_view::npos) {
                    const std::string_view url = line.substr(urlAt, end - urlAt);
                    if (detail::web_url(url) &&
                        url.find(' ') == std::string_view::npos) {
                        push_link(line.substr(i + 1, close - i - 1), url);
                        i = end + 1;
                        continue;
                    }
                }
            }
        }

        if (line[i] == '`') {
            const std::size_t close = line.find('`', i + 1);
            if (close != std::string_view::npos && close > i + 1) {
                detail::push_run(out, line.substr(i + 1, close - i - 1),
                                 palette.code,
                                 afterhours::colors::FontWeight::Regular,
                                 RunStyle{.code = true});
                i = close + 1;
                continue;
            }
        }

        bool paired = false;
        for (const std::string_view d : {std::string_view("**"),
                                         std::string_view("__")}) {
            if (line.compare(i, 2, d) != 0) continue;
            // An underscore inside a word is part of the word.
            if (d[0] == '_' && i > 0 && detail::word_char(line, i - 1)) break;
            const std::size_t close = line.find(d, i + 2);
            if (close != std::string_view::npos && close > i + 2 &&
                !(d[0] == '_' && detail::word_char(line, close + 2))) {
                // Bold can hold code and links of its own; its runs keep
                // the weight unless they ask for more. Most bold is just
                // words, though, and recursing for those would allocate a
                // whole second parse to throw away.
                const std::string_view content =
                    line.substr(i + 2, close - i - 2);
                if (content.find_first_of("`*_[") == std::string_view::npos &&
                    content.find("http") == std::string_view::npos) {
                    detail::push_run(out, content, palette.strong, Weight::Bold);
                    i = close + 2;
                    paired = true;
                    break;
                }
                const Spans inner = inline_spans(
                    line.substr(i + 2, close - i - 2),
                    Palette{palette.strong, palette.code, palette.strong,
                            palette.link});
                const std::size_t base = out.visible.size();
                for (std::size_t k = 0; k < inner.spans.size(); ++k) {
                    const auto& sp = inner.spans[k];
                    if (sp.object) {
                        out.visible += sp.text;
                        out.spans.push_back(sp);
                        out.styles.push_back(inner.styles[k]);
                    } else {
                        detail::push_run(out, sp.text, sp.color, Weight::Bold,
                                         inner.styles[k]);
                    }
                }
                for (auto l : inner.links) {
                    l.off += base;
                    out.links.push_back(std::move(l));
                }
                i = close + 2;
                paired = true;
            }
            break;
        }
        if (paired) continue;

        for (const char d : {'*', '_'}) {
            if (line[i] != d || i + 1 >= n || line[i + 1] == ' ') continue;
            if (d == '_' && i > 0 && detail::word_char(line, i - 1)) continue;
            std::size_t close = line.find(d, i + 1);
            while (close != std::string_view::npos && d == '_' &&
                   detail::word_char(line, close + 1))
                close = line.find(d, close + 1);
            if (close != std::string_view::npos && close > i + 1) {
                // Emphasis can hold code and links of its own, exactly as
                // bold can. Plain words stay one run for the same reason.
                const std::string_view content =
                    line.substr(i + 1, close - i - 1);
                if (content.find_first_of("`*_[") == std::string_view::npos &&
                    content.find("http") == std::string_view::npos) {
                    detail::push_run(out, content, palette.strong,
                                     Weight::Regular, RunStyle{.italic = true});
                    i = close + 1;
                    paired = true;
                    break;
                }
                const Spans inner = inline_spans(
                    line.substr(i + 1, close - i - 1),
                    Palette{palette.strong, palette.code, palette.strong,
                            palette.link});
                const std::size_t base = out.visible.size();
                for (std::size_t k = 0; k < inner.spans.size(); ++k) {
                    const auto& sp = inner.spans[k];
                    if (sp.object) {
                        out.visible += sp.text;
                        out.spans.push_back(sp);
                        out.styles.push_back(inner.styles[k]);
                    } else {
                        RunStyle style = inner.styles[k];
                        if (!style.code) style.italic = true;
                        detail::push_run(out, sp.text, sp.color, sp.weight,
                                         style);
                    }
                }
                for (auto l : inner.links) {
                    l.off += base;
                    out.links.push_back(std::move(l));
                }
                i = close + 1;
                paired = true;
            }
            break;
        }
        if (paired) continue;

        detail::push_run(out, line.substr(i, 1), palette.base);
        ++i;
    }
    return out;
}

}  // namespace hanabi::md
