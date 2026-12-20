#pragma once

// What one source line of a message is, once fences and tables have had
// their turn: prose, a bullet, a numbered item, a quote, or a rule.
//
// The transcript used to print all five as prose, so a quote kept its ">", a
// rule kept its dashes, and a wrapped bullet ran back under its own marker.
// Keeping the classification pure and in one place is what lets the measure
// pass and the draw agree about the indent a line wraps in.

#include <cstddef>
#include <string>
#include <string_view>

namespace hanabi::md {

enum class BlockKind { Prose, Bullet, Ordered, Quote, Rule };

struct Block {
    BlockKind kind = BlockKind::Prose;
    int level = 0;          // list nesting, 0 for the outer list
    std::string marker;     // "1." for a numbered item
    std::string text;       // the line without its marker
};

inline Block classify_block(std::string_view line) {
    std::size_t s = 0;
    while (s < line.size() && line[s] == ' ') ++s;
    const std::string_view rest = line.substr(s);
    const int level = static_cast<int>(s / 2);

    // A rule: dashes, stars, underscores, or the em dashes the line
    // normaliser already turns them into.
    {
        std::string bare;
        for (char c : rest)
            if (c != ' ') bare += c;
        const bool dashes =
            bare.size() >= 3 &&
            (bare.find_first_not_of('-') == std::string::npos ||
             bare.find_first_not_of('*') == std::string::npos ||
             bare.find_first_not_of('_') == std::string::npos);
        bool em = !bare.empty() && bare.size() % 3 == 0;
        for (std::size_t i = 0; em && i < bare.size(); i += 3)
            em = bare.compare(i, 3, "\xe2\x80\x94") == 0;
        if (dashes || (em && bare.size() >= 9))
            return {BlockKind::Rule, 0, {}, {}};
    }

    if (rest.starts_with(">")) {
        std::string_view text = rest.substr(1);
        if (text.starts_with(" ")) text.remove_prefix(1);
        return {BlockKind::Quote, 0, {}, std::string(text)};
    }

    // The normaliser spells a bullet "•  "; a raw marker can still arrive
    // from a path that didn't normalise.
    if (rest.starts_with("\xe2\x80\xa2")) {
        std::string_view text = rest.substr(3);
        while (text.starts_with(" ")) text.remove_prefix(1);
        return {BlockKind::Bullet, level, {}, std::string(text)};
    }
    if (rest.size() >= 2 &&
        (rest[0] == '-' || rest[0] == '*' || rest[0] == '+') &&
        rest[1] == ' ')
        return {BlockKind::Bullet, level, {}, std::string(rest.substr(2))};

    std::size_t d = 0;
    while (d < rest.size() && rest[d] >= '0' && rest[d] <= '9') ++d;
    if (d > 0 && d <= 4 && d + 1 < rest.size() &&
        (rest[d] == '.' || rest[d] == ')') && rest[d + 1] == ' ')
        return {BlockKind::Ordered, level,
                std::string(rest.substr(0, d)) + ".",
                std::string(rest.substr(d + 2))};

    return {BlockKind::Prose, 0, {}, std::string(line)};
}

// How far a block's text sits in from the prose column. The reference's
// film puts bullet text 20pt in and a nested level 14 past that, numbered
// text 17 in, and a quote's text 14 in behind its 2pt rule.
inline float block_indent(const Block& b) {
    switch (b.kind) {
        case BlockKind::Bullet: return 20.0f + 14.0f * b.level;
        case BlockKind::Ordered: return 17.0f + 14.0f * b.level;
        case BlockKind::Quote: return 14.0f;
        default: return 0.0f;
    }
}

}  // namespace hanabi::md
