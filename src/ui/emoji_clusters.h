#pragma once

// Which parts of a chrome title are emoji, and what a title costs once
// those parts draw as pictures instead of replacement marks.
//
// The text stack still can't load a colour face (afterhours_gaps.md #627):
// its atlas holds coverage masks, and Apple Color Emoji's outlines are
// empty. A title doesn't need the whole stack to learn colour, though.
// The library's inline objects already give a label a priced box with a
// texture in it, which is how a web link gets its globe, so
// ui/title_emoji.h hands each cluster found here to CoreText and puts
// the picture in that box. This file stays pure because the splitting
// and the pricing are the parts a test can hold exactly, and because a
// title that measures its emoji one way and draws them another would
// ellipsize in the wrong place.
//
// The classifier isn't a copy of the Unicode database. It names the
// pictographic blocks, flags, keycaps, the BMP symbols whose default
// presentation is emoji, and anything a variation selector explicitly
// asks to present as emoji. Ordinary text symbols stay text: a star or
// a command key in a title should keep the title's ink and face, not
// turn into a picture because a picture became possible.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "../util/ellipsize.h"
#include "../util/small_vector.h"

namespace hanabi::emoji {

// One emoji in a title: a family joined by zero-width joiners, a flag
// pair, a hand and its skin tone, or a single robot. Byte offsets, so
// callers never have to decode the title a second time to slice it.
struct Cluster {
    std::size_t begin = 0;
    std::size_t end = 0;
    bool operator==(const Cluster&) const = default;
};

// The box an emoji gets, in the label's font size. CoreText advances
// every colour cluster this classifier admits by one em, and the font
// size a label carries is already the chrome face's pixel height, so
// one is the honest number rather than a tuned one. The link globe's
// 1.18 carries a gap before the link's words; an emoji in a title
// carries only the space the title itself wrote.
inline constexpr float kWidthEm = 1.0f;

namespace detail {

struct Point {
    std::uint32_t cp = 0;
    std::size_t begin = 0;
    std::size_t end = 0;
};

// Strict enough for titles: an invalid byte stands alone as itself, so
// a broken sequence can't swallow the emoji after it or run past the
// end of a view that isn't NUL-terminated.
inline hanabi::SmallVector<Point, 128> points(std::string_view text) {
    // A title fits inline; only a pathological one spills.
    hanabi::SmallVector<Point, 128> out;
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        std::size_t need = 1;
        std::uint32_t cp = lead;
        if ((lead & 0xE0) == 0xC0) {
            need = 2;
            cp = lead & 0x1F;
        } else if ((lead & 0xF0) == 0xE0) {
            need = 3;
            cp = lead & 0x0F;
        } else if ((lead & 0xF8) == 0xF0) {
            need = 4;
            cp = lead & 0x07;
        }
        bool good = need == 1 && lead < 0x80;
        if (need > 1 && i + need <= text.size()) {
            good = true;
            for (std::size_t k = 1; k < need; ++k) {
                const unsigned char c =
                    static_cast<unsigned char>(text[i + k]);
                if ((c & 0xC0) != 0x80) good = false;
                cp = (cp << 6) | (c & 0x3F);
            }
            // Overlong spellings and surrogates aren't codepoints a
            // title can mean, and CoreText wouldn't draw them either.
            const std::uint32_t floor =
                need == 2 ? 0x80 : need == 3 ? 0x800 : 0x10000;
            good = good && cp >= floor && cp <= 0x10FFFF &&
                   !(cp >= 0xD800 && cp <= 0xDFFF);
        }
        if (!good) {
            need = 1;
            cp = lead;
        }
        out.push_back(Point{cp, i, i + need});
        i += need;
    }
    return out;
}

inline bool regional(std::uint32_t cp) {
    return cp >= 0x1F1E6 && cp <= 0x1F1FF;
}
inline bool skin_tone(std::uint32_t cp) {
    return cp >= 0x1F3FB && cp <= 0x1F3FF;
}

// Symbols whose default presentation is emoji, outside the
// pictographic blocks. A watch and a lightning bolt don't need a
// variation selector to mean the picture.
inline bool default_emoji(std::uint32_t cp) {
    static constexpr std::uint32_t kRanges[][2] = {
        {0x231A, 0x231B}, {0x23E9, 0x23EC}, {0x23F0, 0x23F0},
        {0x23F3, 0x23F3}, {0x25FD, 0x25FE}, {0x2614, 0x2615},
        {0x2648, 0x2653}, {0x267F, 0x267F}, {0x2693, 0x2693},
        {0x26A1, 0x26A1}, {0x26AA, 0x26AB}, {0x26BD, 0x26BE},
        {0x26C4, 0x26C5}, {0x26CE, 0x26CE}, {0x26D4, 0x26D4},
        {0x26EA, 0x26EA}, {0x26F2, 0x26F3}, {0x26F5, 0x26F5},
        {0x26FA, 0x26FA}, {0x26FD, 0x26FD}, {0x2705, 0x2705},
        {0x270A, 0x270B}, {0x2728, 0x2728}, {0x274C, 0x274C},
        {0x274E, 0x274E}, {0x2753, 0x2755}, {0x2757, 0x2757},
        {0x2795, 0x2797}, {0x27B0, 0x27B0}, {0x27BF, 0x27BF},
        {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50}, {0x2B55, 0x2B55},
        {0x1F004, 0x1F004}, {0x1F0CF, 0x1F0CF}, {0x1F170, 0x1F171},
        {0x1F17E, 0x1F17F}, {0x1F18E, 0x1F18E}, {0x1F191, 0x1F19A},
        {0x1F201, 0x1F202}, {0x1F21A, 0x1F21A}, {0x1F22F, 0x1F22F},
        {0x1F232, 0x1F23A}, {0x1F250, 0x1F251},
    };
    if ((cp >= 0x1F300 && cp <= 0x1F5FF) ||
        (cp >= 0x1F600 && cp <= 0x1F64F) ||
        (cp >= 0x1F680 && cp <= 0x1F6FF) ||
        (cp >= 0x1F900 && cp <= 0x1F9FF) ||
        (cp >= 0x1FA00 && cp <= 0x1FAFF))
        return true;
    for (const auto& range : kRanges)
        if (cp >= range[0] && cp <= range[1]) return true;
    return false;
}

// A variation selector is the title asking for the picture by name, so
// the bar is lower: the symbol and dingbat blocks, the arrows that
// have emoji forms, and the handful of signs outside both. A letter
// wearing one doesn't become emoji, because nobody's variation
// selector turns prose into a picture.
inline bool emoji_presentation_base(std::uint32_t cp) {
    return cp == 0x00A9 || cp == 0x00AE || cp == 0x203C || cp == 0x2049 ||
           cp == 0x2122 || cp == 0x2139 ||
           (cp >= 0x2194 && cp <= 0x2B55) || cp == 0x3030 || cp == 0x303D ||
           cp == 0x3297 || cp == 0x3299 || default_emoji(cp);
}

inline bool base_at(const hanabi::SmallVector<Point, 128>& points, std::size_t i) {
    if (i >= points.size()) return false;
    const std::uint32_t cp = points[i].cp;
    if (default_emoji(cp) || regional(cp)) return true;
    return i + 1 < points.size() && points[i + 1].cp == 0xFE0F &&
           emoji_presentation_base(cp);
}

// Everything that belongs to the cluster starting at `i`, as the index
// just past it: modifiers, a flag's second half or its tags, and each
// joined base with modifiers of its own.
inline std::size_t cluster_end(const hanabi::SmallVector<Point, 128>& points,
                               std::size_t i) {
    std::size_t at = i + 1;
    if (regional(points[i].cp)) {
        if (at < points.size() && regional(points[at].cp)) ++at;
        return at;
    }
    for (;;) {
        while (at < points.size()) {
            const std::uint32_t cp = points[at].cp;
            if (cp == 0xFE0F || cp == 0xFE0E || skin_tone(cp) ||
                (cp >= 0xE0020 && cp <= 0xE007F))
                ++at;
            else
                break;
        }
        // A joiner only joins when an emoji actually follows it. A
        // stray one at the end of a title stays with the text, where
        // the renderer already makes it invisible.
        if (at + 1 < points.size() && points[at].cp == 0x200D &&
            base_at(points, at + 1)) {
            at += 2;
            continue;
        }
        return at;
    }
}

}  // namespace detail

inline std::vector<Cluster> clusters(std::string_view text) {
    // Titles are mostly ordinary words, and every row asks every
    // frame. Every cluster this file admits starts with one of these
    // lead bytes -- the pictographic blocks, the symbol blocks, or
    // the enclosing mark behind a keycap digit -- so a Chinese or
    // Arabic title doesn't pay for a decode that can only say no.
    bool possible = false;
    for (const unsigned char c : text)
        if (c == 0xC2 || c == 0xE2 || c == 0xE3 || c == 0xF0) {
            possible = true;
            break;
        }
    if (!possible) return {};
    const auto points = detail::points(text);
    std::vector<Cluster> out;
    for (std::size_t i = 0; i < points.size();) {
        const std::uint32_t cp = points[i].cp;
        // A keycap is a digit the text face holds perfectly well until
        // the enclosing mark says it's a key.
        if ((cp == '#' || cp == '*' || (cp >= '0' && cp <= '9')) &&
            i + 1 < points.size()) {
            std::size_t at = i + 1;
            if (points[at].cp == 0xFE0F) ++at;
            if (at < points.size() && points[at].cp == 0x20E3) {
                out.push_back(Cluster{points[i].begin, points[at].end});
                i = at + 1;
                continue;
            }
        }
        if (!detail::base_at(points, i)) {
            ++i;
            continue;
        }
        const std::size_t end = detail::cluster_end(points, i);
        out.push_back(Cluster{points[i].begin, points[end - 1].end});
        i = end;
    }
    return out;
}

// What a title advances once its emoji are boxes. The plain stretches
// go to the caller's ruler untouched, so kerning inside a stretch
// still counts; only the seams a picture makes are new, and a picture
// doesn't kern with the letter beside it in any renderer.
template <typename Measure>
inline float advance(std::string_view text, float font_px,
                     Measure&& measure_plain) {
    const std::vector<Cluster> found = clusters(text);
    if (found.empty()) return measure_plain(text);
    float total = 0.0f;
    std::size_t at = 0;
    for (const Cluster cluster : found) {
        if (cluster.begin > at)
            total += measure_plain(text.substr(at, cluster.begin - at));
        total += kWidthEm * font_px;
        at = cluster.end;
    }
    if (at < text.size()) total += measure_plain(text.substr(at));
    return total;
}

// Ellipsize a title whose emoji draw as boxes. Titles without emoji
// keep the ordinary path and its costs exactly, which is nearly all
// of them. `measure` takes a NUL-terminated plain stretch, the shape
// the app's own rulers already have.
template <typename Measure>
inline std::string fit(const std::string& text, float max_w, float font_px,
                       Measure&& measure) {
    const std::vector<Cluster> found = clusters(text);
    if (found.empty()) return hanabi::text::fit_to_width(text, max_w, measure);
    const auto priced = [&](std::string_view part) {
        return advance(part, font_px, [&](std::string_view plain) {
            return measure(std::string(plain).c_str());
        });
    };
    std::string fitted = hanabi::text::fit_to_width(
        text, max_w, [&](const char* s) { return priced(s); });
    // The ellipsizer cuts on codepoint boundaries, and a family is
    // seven of those. Half a cluster measures as the same box the
    // whole one does, so the cut can land inside one; the title gets
    // the whole picture where it fits and loses it cleanly where it
    // doesn't, rather than showing one parent of a family.
    const std::string_view ellipsis = hanabi::text::kEllipsis;
    if (fitted.size() < ellipsis.size() ||
        std::string_view(fitted).substr(fitted.size() - ellipsis.size()) !=
            ellipsis)
        return fitted;
    const std::size_t cut = fitted.size() - ellipsis.size();
    for (const Cluster cluster : found) {
        if (cut <= cluster.begin || cut >= cluster.end) continue;
        const std::string whole =
            text.substr(0, cluster.end) + std::string(ellipsis);
        if (priced(whole) <= max_w) return whole;
        std::string kept = text.substr(0, cluster.begin);
        while (!kept.empty() && kept.back() == ' ') kept.pop_back();
        return kept + std::string(ellipsis);
    }
    return fitted;
}

}  // namespace hanabi::emoji
