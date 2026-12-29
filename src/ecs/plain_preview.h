#pragma once

// A session preview as one plain line of text.
//
// Previews arrive as whatever the agent wrote, markdown and all, and
// every surface that shows one in a plain label used to show the markup
// too: Home cards read `**Shipped** the [guide](https://…)` where the
// transcript, which parses the same text properly, reads a sentence.
// That's the fastest "not a real product" tell there is, and it sat on
// the first screen.
//
// This is the one conversion those labels share. Digest cards, the
// catalog boards, the palette and the mention picker all ask here, so
// they can't drift into four ideas of what a preview says. Inline
// markup goes through the transcript's own parser (ui/md_spans.h)
// rather than a second one, and the block markers a one-line label has
// no way to honour -- headings, fences, bullets, quotes, table rules --
// drop around it. Redaction runs first, for the same reason it runs in
// the transcript: a preview is agent text on screen.
//
// What it doesn't do is render markdown. A card's sub-line is a muted
// label, not a document, so bold doesn't survive as bold and a link
// keeps its label without staying clickable. The words are the point.

#include <cstddef>
#include <string>
#include <string_view>

#include "../ui/md_spans.h"
#include "../util/prof.h"
#include "../util/text_cache.h"
#include "redact_secrets.h"

namespace ecs::preview_detail {

inline std::string_view trimmed(std::string_view v) {
    const size_t a = v.find_first_not_of(" \t\r");
    if (a == std::string_view::npos) return {};
    const size_t b = v.find_last_not_of(" \t\r");
    return v.substr(a, b - a + 1);
}

// Links and images keep their label, whatever the address is. The
// transcript's parser only recognises web addresses, which is right
// where a link has to be clickable and wrong here: `[the file](src/x.h)`
// and a local image would keep their brackets in a card. Autolinks keep
// the address itself, since that's all they carry.
inline std::string links_to_labels(std::string_view line) {
    std::string out;
    size_t i = 0;
    while (i < line.size()) {
        size_t lb = i;
        if (line[i] == '!' && i + 1 < line.size() && line[i + 1] == '[')
            lb = i + 1;
        if (line[lb] == '[') {
            const size_t close = line.find("](", lb + 1);
            if (close != std::string_view::npos) {
                const size_t end = line.find(')', close + 2);
                const std::string_view url =
                    end == std::string_view::npos
                        ? std::string_view{}
                        : line.substr(close + 2, end - close - 2);
                // An address, optionally with a title. Prose that happens
                // to hold brackets and parentheses -- `[see above] (the
                // second one)` has the space, `(1)` alone doesn't -- is
                // kept by asking the first word to look like a target.
                const std::string_view target =
                    url.substr(0, url.find_first_of(" \t"));
                if (!target.empty() &&
                    (target.find("://") != std::string_view::npos ||
                     target.find('/') != std::string_view::npos ||
                     target.find('.') != std::string_view::npos ||
                     target.starts_with("#") || target.starts_with("mailto:"))) {
                    out.append(line.substr(lb + 1, close - lb - 1));
                    i = end + 1;
                    continue;
                }
            }
        }
        if (line[i] == '<' &&
            (line.compare(i + 1, 8, "https://") == 0 ||
             line.compare(i + 1, 7, "http://") == 0)) {
            const size_t end = line.find('>', i + 1);
            if (end != std::string_view::npos) {
                out.append(line.substr(i + 1, end - i - 1));
                i = end + 1;
                continue;
            }
        }
        out.push_back(line[i++]);
    }
    return out;
}

// Strikethrough, which the transcript parser doesn't know. Paired only,
// so a lone `~~` in a path or a diff hunk survives.
inline std::string drop_strikethrough(std::string_view line) {
    std::string out;
    size_t i = 0;
    while (i < line.size()) {
        if (line.compare(i, 2, "~~") == 0) {
            const size_t close = line.find("~~", i + 2);
            if (close != std::string_view::npos && close > i + 2) {
                out.append(line.substr(i + 2, close - i - 2));
                i = close + 2;
                continue;
            }
        }
        out.push_back(line[i++]);
    }
    return out;
}

// One line's inline markup, as its words. The palette is a dummy: only
// the visible text matters, and asking the transcript's parser for it
// is what keeps a card and a message agreeing about `**bold**`, code,
// emphasis inside a word, and where a bare address ends.
inline std::string inline_plain(std::string_view line) {
    static const hanabi::md::Palette kInk{
        afterhours::Color{255, 255, 255, 255},
        afterhours::Color{255, 255, 255, 255},
        afterhours::Color{255, 255, 255, 255},
    };
    const std::string linked = drop_strikethrough(links_to_labels(line));
    return hanabi::md::inline_spans(linked, kInk).visible;
}

// A fence line: three or more backticks or tildes, with whatever
// language the writer named. Returns the marker character, or 0.
inline char fence_of(std::string_view line) {
    const std::string_view t = trimmed(line);
    if (t.size() < 3 || (t.front() != '`' && t.front() != '~')) return 0;
    size_t n = 0;
    while (n < t.size() && t[n] == t.front()) ++n;
    return n >= 3 ? t.front() : 0;
}

// A line that carries structure and no words: a rule, a setext
// underline, a table's separator row, a reference-link definition.
inline bool structure_only(std::string_view line) {
    const std::string_view t = trimmed(line);
    if (t.empty()) return true;
    if (t.size() >= 3 && t.find_first_not_of("-*_ \t") == std::string_view::npos)
        return true;
    if (t.find_first_not_of("= \t") == std::string_view::npos) return true;
    if (t.find('|') != std::string_view::npos &&
        t.find_first_not_of("|-: \t") == std::string_view::npos)
        return true;
    // `[guide]: https://…` defines a link the label already spent.
    if (t.front() == '[') {
        const size_t close = t.find("]:");
        if (close != std::string_view::npos &&
            trimmed(t.substr(close + 2)).find("://") != std::string_view::npos)
            return true;
    }
    return false;
}

// The words of one block line, with its marker gone. Quotes nest, a
// heading may close with hashes, a task carries its box, and a table
// row's pipes become spaces. A ticket number after a hash isn't a
// heading and `2026.` isn't a list, so both need the shape markdown
// actually asks for.
inline std::string block_plain(std::string_view line) {
    std::string_view t = trimmed(line);
    while (t.starts_with(">")) t = trimmed(t.substr(1));
    if (t.starts_with("#")) {
        size_t n = 0;
        while (n < t.size() && t[n] == '#') ++n;
        if (n <= 6 && n < t.size() && (t[n] == ' ' || t[n] == '\t')) {
            t = trimmed(t.substr(n));
            while (t.ends_with("#")) t.remove_suffix(1);
            t = trimmed(t);
        }
    }
    if (t.size() >= 2 &&
        (t[0] == '-' || t[0] == '*' || t[0] == '+') &&
        (t[1] == ' ' || t[1] == '\t')) {
        t = trimmed(t.substr(1));
        if (t.starts_with("[ ]") || t.starts_with("[x]") ||
            t.starts_with("[X]"))
            t = trimmed(t.substr(3));
    } else {
        size_t n = 0;
        while (n < t.size() && t[n] >= '0' && t[n] <= '9') ++n;
        if (n >= 1 && n <= 3 && n + 1 < t.size() &&
            (t[n] == '.' || t[n] == ')') && t[n + 1] == ' ')
            t = trimmed(t.substr(n + 1));
    }
    std::string out(t);
    // A table row, not a bitwise or: pipes at an edge, or enough of
    // them to be columns.
    size_t pipes = 0;
    for (const char c : out) pipes += c == '|' ? 1 : 0;
    if (pipes >= 2 || t.starts_with("|") || t.ends_with("|"))
        for (char& c : out)
            if (c == '|') c = ' ';
    return out;
}

// Whitespace as one space, control characters and the inline-object
// placeholder (U+FFFC, which the link parser puts before a bare
// address and a plain label would draw as a box) gone. Everything else
// keeps its bytes, joiners included: an emoji sequence and an Arabic
// word both need theirs.
inline std::string one_line(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool space = false;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (text.compare(i, 3, "\xef\xbf\xbc") == 0) {  // U+FFFC
            i += 3;
            continue;
        }
        if (text.compare(i, 2, "\xc2\xa0") == 0 ||  // no-break space
            c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = !out.empty();
            i += c < 0x80 ? 1 : 2;
            continue;
        }
        if (c < 0x20 || c == 0x7f) {
            ++i;
            continue;
        }
        if (space) {
            out.push_back(' ');
            space = false;
        }
        out.push_back(text[i++]);
    }
    return out;
}

inline std::string build_plain_preview(const std::string& raw) {
    const std::string redacted = hanabi::redact::redact_secrets(raw);
    std::string out;
    char fence = 0;
    size_t at = 0;
    while (at <= redacted.size()) {
        const size_t nl = redacted.find('\n', at);
        const std::string_view line(
            redacted.data() + at,
            (nl == std::string::npos ? redacted.size() : nl) - at);
        if (const char f = fence_of(line)) {
            // The fence and its language go; the code inside is what the
            // preview was about, so it stays, without inline parsing --
            // backticks and asterisks in code are code.
            if (fence == 0) fence = f;
            else if (f == fence) fence = 0;
        } else if (fence != 0) {
            if (!out.empty()) out.push_back(' ');
            out.append(trimmed(line));
        } else if (!structure_only(line)) {
            const std::string words = inline_plain(block_plain(line));
            if (!trimmed(words).empty()) {
                if (!out.empty()) out.push_back(' ');
                out += words;
            }
        }
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
    return one_line(out);
}

}  // namespace ecs::preview_detail

namespace ecs {

// The preview a plain label draws, memoized on the raw text the way a
// card's title is (MainPaneSystem::card_title). A digest's pitch pass
// asks for every card in the list and the card asks again, so this runs
// a few hundred times a frame over text that hasn't moved; the entries
// cover a large catalog's previews rather than one screen's, because
// the pitch pass is the caller that walks the whole list. The returned
// reference is the cache's, so a caller reads it now rather than
// holding it across work that could evict it.
inline const std::string& plain_preview(std::string_view raw) {
    static constexpr std::size_t kPreviewEntries = 2048;
    static hanabi::text::TextKeyCache<std::string> memo(kPreviewEntries);
    const float shared = hanabi::redact::broadcast_mode() ? 1.0f : 0.0f;
    if (const std::string* hit = memo.find(raw, 0.0f, shared)) {
        hanabi::prof::tick("cache.preview_hit");
        return *hit;
    }
    hanabi::prof::tick("cache.preview_miss");
    return memo.put(raw, 0.0f, shared,
                    preview_detail::build_plain_preview(std::string(raw)));
}

}  // namespace ecs
