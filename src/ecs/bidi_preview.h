#pragma once

// Right-to-left order for one preview line, app-side.
//
// The library shapes Arabic beautifully and orders almost nothing. Its
// shape_arabic reverses every word in a label the moment any Arabic
// appears, so "Deploy مرحبا بالعالم today" came back with the English
// swapped end for end, and Hebrew gets no reordering at all -- its
// letters draw in logical order, which reads backwards. Vendor isn't
// ours to edit, and the general fix belongs upstream (afterhours_gaps.md
// #673), so this is a stand-in with a stated border: a preview sub-line
// is one line of plain text, and that's what this orders. The transcript,
// the sidebar and every other label still take the library's answer.
//
// What's implemented is the Unicode bidi algorithm (UAX #9) for a single
// paragraph with no explicit formatting: first-strong base direction
// (P2/P3), the weak rules W1-W7, neutral resolution N1/N2, implicit
// levels I1/I2, trailing whitespace L1, and L2 reordering with bracket
// mirroring. What isn't:
//
//   * embeddings, isolates and explicit controls (X1-X10, BD6). A
//     preview is a line an agent wrote, not a document with nested
//     direction, and a stray control character is treated as a neutral.
//   * bracket-pair resolution (N0). Brackets resolve as ordinary
//     neutrals, which is right for the shapes a preview holds -- a
//     parenthetical, a quoted phrase -- and can differ from the full
//     algorithm where pairs nest around mixed text.
//   * line breaking (L1's line rules, L3/L4). There's one line here by
//     construction, and it clips rather than wraps, so a long preview
//     loses its visual tail instead of reflowing. That's the same
//     clipping the label always did, not a new promise.
//   * shaping for joining scripts beyond Arabic, and full bidi-class
//     tables. Arabic goes to the library's shaper, Hebrew is reversed by
//     cluster here, and the classes below cover the scripts this app can
//     actually draw rather than pretending to be DerivedBidiClass.
//
// The rendering unit is a run, because that's what a label can hold
// safely. Reordering runs and fixing each run's insides by its level's
// parity gives exactly the codepoint order L2 asks for: a run takes part
// in every reversal at or below its level, so odd levels come out
// reversed and even ones don't. Splitting runs by script as well as
// level is what lets a pure Arabic word reach the library's shaper in
// logical order, with nothing beside it for the library to swap.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../util/text_cache.h"

namespace ecs::bidi {

enum class Kind {
    Other,        // Latin, digits, neutrals: drawn as handed over
    Arabic,       // logical order; the library shapes and reverses it
    Reversed,     // Hebrew and friends: reversed here, by cluster
    ArabicDigits, // see visual_runs: handed over backwards on purpose
};

struct Run {
    std::string text;  // what the label gets, not always what it shows
    Kind kind = Kind::Other;
    int level = 0;
};

namespace detail {

enum class Class { L, R, AL, EN, AN, NSM, ES, ET, CS, WS, ON };

struct Item {
    std::string text;  // one cluster: a base and what rides on it
    std::uint32_t cp = 0;
    Class cls = Class::ON;
    Class original = Class::ON;
    Kind kind = Kind::Other;
    int level = 0;
};

inline bool between(std::uint32_t cp, std::uint32_t a, std::uint32_t b) {
    return cp >= a && cp <= b;
}

inline bool is_mark(std::uint32_t cp) {
    return between(cp, 0x0300, 0x036F) || between(cp, 0x0483, 0x0489) ||
           between(cp, 0x0591, 0x05BD) || cp == 0x05BF ||
           between(cp, 0x05C1, 0x05C2) || between(cp, 0x05C4, 0x05C7) ||
           between(cp, 0x0610, 0x061A) || between(cp, 0x064B, 0x065F) ||
           cp == 0x0670 || between(cp, 0x06D6, 0x06ED) ||
           between(cp, 0x0711, 0x0711) || between(cp, 0x0730, 0x074A) ||
           between(cp, 0x07A6, 0x07B0) || between(cp, 0x20D0, 0x20FF) ||
           between(cp, 0xFE00, 0xFE0F) || between(cp, 0xFE20, 0xFE2F) ||
           between(cp, 0x1F3FB, 0x1F3FF) || between(cp, 0xE0100, 0xE01EF);
}

inline bool is_arabic_digits(std::uint32_t cp) {
    return between(cp, 0x0660, 0x0669) || between(cp, 0x06F0, 0x06F9);
}

// Arabic letters and their punctuation together, because the library's
// shaper reverses a word whole and an Arabic comma belongs to the word
// it follows. The ranges are the ones that shaper recognises, plus the
// extension block, which it doesn't -- a word made only of those letters
// keeps its order from the runs and loses only its joining.
inline bool is_arabic(std::uint32_t cp) {
    return between(cp, 0x0600, 0x06FF) || between(cp, 0x0750, 0x077F) ||
           between(cp, 0x08A0, 0x08FF) || between(cp, 0xFB50, 0xFDFF) ||
           between(cp, 0xFE70, 0xFEFF);
}

inline bool is_hebrew_or_rtl(std::uint32_t cp) {
    return between(cp, 0x0590, 0x05FF) || between(cp, 0x0700, 0x074F) ||
           between(cp, 0x0780, 0x07BF) || between(cp, 0x07C0, 0x07FF) ||
           between(cp, 0x0800, 0x085F) || between(cp, 0xFB1D, 0xFB4F);
}

// Letters this app can draw, broadly. Not DerivedBidiClass: a script
// nobody bundled a face for draws as a replacement whatever it's
// classified as, and a wrong guess there costs less than a table nobody
// here would maintain.
inline bool is_ltr_letter(std::uint32_t cp) {
    if (between(cp, 'A', 'Z') || between(cp, 'a', 'z')) return true;
    if (cp < 0x80) return false;
    return between(cp, 0x00C0, 0x024F) || between(cp, 0x0250, 0x02AF) ||
           between(cp, 0x0370, 0x058F) || between(cp, 0x0900, 0x167F) ||
           between(cp, 0x1680, 0x18AA) || between(cp, 0x1E00, 0x1FFF) ||
           between(cp, 0x2C00, 0x2C5F) || between(cp, 0x3040, 0x33FF) ||
           between(cp, 0x3400, 0x9FFF) || between(cp, 0xA000, 0xA71F) ||
           between(cp, 0xAC00, 0xD7AF) || between(cp, 0xF900, 0xFAFF) ||
           between(cp, 0xFF21, 0xFF3A) || between(cp, 0xFF41, 0xFF5A) ||
           between(cp, 0xFF66, 0xFF9D) || between(cp, 0x20000, 0x2FA1F);
}

inline Class classify(std::uint32_t cp) {
    if (cp == ' ' || cp == '\t' || cp == 0x1680) return Class::WS;
    if (is_mark(cp)) return Class::NSM;
    if (between(cp, '0', '9') || between(cp, 0x06F0, 0x06F9) ||
       between(cp, 0xFF10, 0xFF19))
        return Class::EN;
    if (between(cp, 0x0660, 0x0669)) return Class::AN;
    if (is_arabic(cp)) return Class::AL;
    if (is_hebrew_or_rtl(cp)) return Class::R;
    if (cp == '+' || cp == '-' || cp == 0x2212) return Class::ES;
    if (cp == '#' || cp == '$' || cp == '%' || between(cp, 0x00A2, 0x00A5) ||
        cp == 0x00B0 || cp == 0x00B1 || between(cp, 0x20A0, 0x20BF))
        return Class::ET;
    if (cp == ',' || cp == '.' || cp == '/' || cp == ':' || cp == 0x00A0 ||
        cp == 0x2044)
        return Class::CS;
    if (is_ltr_letter(cp)) return Class::L;
    return Class::ON;
}

inline Kind kind_of(std::uint32_t cp) {
    if (is_arabic_digits(cp)) return Kind::ArabicDigits;
    if (is_arabic(cp)) return Kind::Arabic;
    if (is_hebrew_or_rtl(cp)) return Kind::Reversed;
    return Kind::Other;
}

// Clusters, not codepoints: reversing a Hebrew word must not strand its
// vowel points on the wrong letter, and an emoji family is one thing in
// the order even though it's seven codepoints. Marks, joiners, skin
// tones and a flag's second half ride on the cluster before them.
inline std::vector<Item> clusters(std::string_view text) {
    std::vector<Item> out;
    bool join_next = false;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        std::uint32_t cp = c;
        size_t len = 1;
        if (c >= 0xF0) { cp = c & 7; len = 4; }
        else if (c >= 0xE0) { cp = c & 15; len = 3; }
        else if (c >= 0xC0) { cp = c & 31; len = 2; }
        if (i + len > text.size()) len = text.size() - i;
        for (size_t k = 1; k < len; ++k)
            cp = (cp << 6) |
                 (static_cast<unsigned char>(text[i + k]) & 0x3F);
        const std::string_view bytes = text.substr(i, len);
        i += len;
        const bool flag_half =
            between(cp, 0x1F1E6, 0x1F1FF) && !out.empty() &&
            between(out.back().cp, 0x1F1E6, 0x1F1FF) &&
            out.back().text.size() == 4;
        if (!out.empty() &&
            (join_next || is_mark(cp) || cp == 0x200C || flag_half)) {
            out.back().text.append(bytes);
            join_next = cp == 0x200D;
            continue;
        }
        if (cp == 0x200D && !out.empty()) {
            out.back().text.append(bytes);
            join_next = true;
            continue;
        }
        join_next = false;
        Item item;
        item.text = std::string(bytes);
        item.cp = cp;
        item.cls = item.original = classify(cp);
        item.kind = kind_of(cp);
        out.push_back(std::move(item));
    }
    return out;
}

inline std::uint32_t mirrored(std::uint32_t cp) {
    switch (cp) {
        case '(': return ')';
        case ')': return '(';
        case '[': return ']';
        case ']': return '[';
        case '{': return '}';
        case '}': return '{';
        case '<': return '>';
        case '>': return '<';
        case 0x00AB: return 0x00BB;
        case 0x00BB: return 0x00AB;
        case 0x2039: return 0x203A;
        case 0x203A: return 0x2039;
        case 0x2045: return 0x2046;
        case 0x2046: return 0x2045;
        case 0x27E6: return 0x27E7;
        case 0x27E7: return 0x27E6;
        case 0x27E8: return 0x27E9;
        case 0x27E9: return 0x27E8;
        case 0x3008: return 0x3009;
        case 0x3009: return 0x3008;
        case 0x300A: return 0x300B;
        case 0x300B: return 0x300A;
        case 0x3010: return 0x3011;
        case 0x3011: return 0x3010;
        case 0xFF08: return 0xFF09;
        case 0xFF09: return 0xFF08;
        default: return cp;
    }
}

inline std::string encode(std::uint32_t cp) {
    std::string out;
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    return out;
}

}  // namespace detail

// Whether a line holds right-to-left text at all. Cards that don't keep
// the single label they always had, so this has to be cheap for them:
// ASCII answers in one pass, and only a line with something beyond it
// gets decoded.
inline bool needs_bidi(std::string_view text) {
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        std::uint32_t cp = c & (c >= 0xF0 ? 7 : c >= 0xE0 ? 15 : 31);
        size_t len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
        if (i + len > text.size()) len = text.size() - i;
        for (size_t k = 1; k < len; ++k)
            cp = (cp << 6) |
                 (static_cast<unsigned char>(text[i + k]) & 0x3F);
        if (detail::kind_of(cp) != Kind::Other) return true;
        i += len;
    }
    return false;
}

// One paragraph's runs in visual order, left to right, each holding the
// text its label should get. Arabic stays logical because the library
// shapes and reverses it; Arabic-Indic digits go over backwards for the
// same reason in miniature, since the library reverses any word holding
// an Arabic codepoint and `١٢٣` alone would otherwise draw ٣٢١.
inline std::vector<Run> visual_runs(std::string_view text) {
    using namespace detail;
    std::vector<Item> items = clusters(text);
    if (items.empty()) return {};

    // P2/P3: the first strong character decides the paragraph, and a
    // paragraph with none runs left to right.
    int base = 0;
    for (const auto& item : items) {
        if (item.cls == Class::L) break;
        if (item.cls == Class::R || item.cls == Class::AL) {
            base = 1;
            break;
        }
    }
    const Class embedding = base == 1 ? Class::R : Class::L;

    // W1: a mark takes the class before it (clusters already absorbed
    // most of them, so this is a mark with nothing to ride on).
    for (size_t i = 0; i < items.size(); ++i)
        if (items[i].cls == Class::NSM)
            items[i].cls = i > 0 ? items[i - 1].cls : embedding;
    const auto strong_before = [&](size_t i) {
        while (i > 0) {
            --i;
            if (items[i].cls == Class::L || items[i].cls == Class::R ||
                items[i].cls == Class::AL)
                return items[i].cls;
        }
        return embedding;
    };
    // W2: European digits in Arabic company count as Arabic numbers.
    for (size_t i = 0; i < items.size(); ++i)
        if (items[i].cls == Class::EN && strong_before(i) == Class::AL)
            items[i].cls = Class::AN;
    // W3: Arabic letters are strong right from here on.
    for (auto& item : items)
        if (item.cls == Class::AL) item.cls = Class::R;
    // W4: one separator between numbers joins them.
    for (size_t i = 1; i + 1 < items.size(); ++i) {
        if (items[i].cls == Class::CS &&
            items[i - 1].cls == items[i + 1].cls &&
            (items[i - 1].cls == Class::EN || items[i - 1].cls == Class::AN))
            items[i].cls = items[i - 1].cls;
        else if (items[i].cls == Class::ES && items[i - 1].cls == Class::EN &&
                 items[i + 1].cls == Class::EN)
            items[i].cls = Class::EN;
    }
    // W5: terminators touching European digits join them, so `$100` and
    // `100%` travel as one number.
    for (size_t i = 0; i < items.size();) {
        if (items[i].cls != Class::ET) {
            ++i;
            continue;
        }
        size_t j = i;
        while (j < items.size() && items[j].cls == Class::ET) ++j;
        if ((i > 0 && items[i - 1].cls == Class::EN) ||
            (j < items.size() && items[j].cls == Class::EN))
            for (size_t k = i; k < j; ++k) items[k].cls = Class::EN;
        i = j;
    }
    // W6: the rest of the weak punctuation is neutral.
    for (auto& item : items)
        if (item.cls == Class::ET || item.cls == Class::ES ||
            item.cls == Class::CS)
            item.cls = Class::ON;
    // W7: European digits after a left-to-right strong are left-to-right
    // text, which is why a number in an English sentence doesn't move.
    for (size_t i = 0; i < items.size(); ++i)
        if (items[i].cls == Class::EN && strong_before(i) == Class::L)
            items[i].cls = Class::L;

    // N1/N2: neutrals between agreeing neighbours agree with them --
    // numbers count as right for this -- and the rest take the
    // paragraph's direction.
    const auto neutral_side = [](Class c) {
        return c == Class::EN || c == Class::AN ? Class::R : c;
    };
    for (size_t i = 0; i < items.size();) {
        if (items[i].cls != Class::WS && items[i].cls != Class::ON) {
            ++i;
            continue;
        }
        size_t j = i;
        while (j < items.size() &&
               (items[j].cls == Class::WS || items[j].cls == Class::ON))
            ++j;
        const Class before =
            i > 0 ? neutral_side(items[i - 1].cls) : embedding;
        const Class after =
            j < items.size() ? neutral_side(items[j].cls) : embedding;
        const Class resolved = before == after ? before : embedding;
        for (size_t k = i; k < j; ++k) items[k].cls = resolved;
        i = j;
    }

    // I1/I2, then L1 for the whitespace a line ends with.
    for (auto& item : items) {
        if (base == 0)
            item.level = item.cls == Class::R ? 1
                         : item.cls == Class::L ? 0 : 2;
        else
            item.level = item.cls == Class::R ? 1 : 2;
    }
    for (size_t i = items.size(); i > 0 && items[i - 1].original == Class::WS;
         --i)
        items[i - 1].level = base;

    // Runs by level and script, still in logical order.
    struct Logical {
        std::vector<const Item*> items;
        Kind kind;
        int level;
    };
    std::vector<Logical> runs;
    for (const auto& item : items) {
        if (runs.empty() || runs.back().level != item.level ||
            runs.back().kind != item.kind)
            runs.push_back(Logical{{}, item.kind, item.level});
        runs.back().items.push_back(&item);
    }
    // L2: reverse each contiguous stretch at or above each level, from
    // the highest down to the lowest odd one.
    int highest = 0;
    for (const auto& run : runs) highest = std::max(highest, run.level);
    for (int level = highest; level >= 1; --level) {
        for (size_t i = 0; i < runs.size();) {
            if (runs[i].level < level) {
                ++i;
                continue;
            }
            size_t j = i;
            while (j < runs.size() && runs[j].level >= level) ++j;
            std::reverse(runs.begin() + static_cast<long>(i),
                         runs.begin() + static_cast<long>(j));
            i = j;
        }
    }

    std::vector<Run> out;
    for (const auto& run : runs) {
        std::vector<const Item*> order = run.items;
        const bool odd = run.level % 2 == 1;
        if (run.kind == Kind::Arabic) {
            // Logical, for the shaper. Its level is odd wherever it sits,
            // so the library's own reversal is the one L2 wants.
        } else if (run.kind == Kind::ArabicDigits) {
            // The library flips this label, so hand it the opposite of
            // the visual order. Numbers sit at an even level and read
            // forwards, which makes that a plain reversal in practice.
            if (!odd) std::reverse(order.begin(), order.end());
        } else if (odd) {
            std::reverse(order.begin(), order.end());
        }
        Run result{{}, run.kind, run.level};
        for (const Item* item : order) {
            const std::uint32_t mirror = mirrored(item->cp);
            if (odd && mirror != item->cp && run.kind != Kind::Arabic)
                result.text += encode(mirror) +
                               item->text.substr(encode(item->cp).size());
            else
                result.text += item->text;
        }
        out.push_back(std::move(result));
    }
    return out;
}

// The runs a card draws, memoized on the line the way the preview itself
// is. A card rebuilds every frame over text that hasn't moved, and
// ordering it again would allocate a cluster per character to learn the
// same answer.
inline const std::vector<Run>& preview_runs(std::string_view text) {
    static constexpr std::size_t kRunEntries = 512;
    static hanabi::text::TextKeyCache<std::vector<Run>> memo(kRunEntries);
    if (const std::vector<Run>* hit = memo.find(text, 0.0f, 0.0f))
        return *hit;
    return memo.put(text, 0.0f, 0.0f, visual_runs(text));
}

}  // namespace ecs::bidi
