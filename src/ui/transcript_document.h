#pragma once

// A transcript body as a document somebody can read without pixels.
//
// The renderer draws a reply as labels, hosts and hover targets, and the
// accessibility publisher used to mistake every one of those click
// listeners for a control. A heading, a paragraph, three code lines and
// the date under them all arrived as buttons, in entity order, with the
// table's own cells nowhere at all. This file is the other reading of
// the same source: headings keep their level, lists and tables keep
// their shape, code keeps its lines, and a link keeps its address
// instead of becoming a globe character in the middle of a sentence.
//
// It deliberately isn't a second markdown engine. Inline marks go
// through md_spans.h, the parser that decides what the window paints,
// and block kinds and table separators come from the same pure helpers
// the measure pass uses. What's here is only the grouping a document
// needs and a label doesn't: consecutive list items are one list, a
// quote is one quote, and a fence is one code block rather than a row
// of selectable lines. The caller hands in text that's already been
// through the transcript's redactor, because a document a screen
// reader can read is still a display surface.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "md_blocks.h"
#include "md_image.h"
#include "md_spans.h"
#include "md_table_ops.h"

namespace hanabi::transcript_document {

enum class Kind { Paragraph, Heading, List, Quote, Code, Table, Image };

struct Link {
    std::string label;
    std::string url;
};

struct Item {
    std::string text;
    std::string marker;  // "1." where the source numbered it
    int level = 0;       // list nesting, 0 for the outer list
    std::vector<Link> links;
};

struct Block {
    Kind kind = Kind::Paragraph;
    int level = 0;       // a heading's markdown level, 1-6
    std::string text;    // prose, a heading, code, or an image's alt
    std::string label;   // a fence's language, as the source wrote it
    std::vector<Link> links;
    std::vector<Item> items;                    // a list's items
    std::vector<std::vector<std::string>> rows; // a table, header first
};

// One line as speech: the visible words the renderer paints, minus the
// inline-object placeholder it parks in front of a web link, with the
// links themselves kept beside the words. The placeholder matters
// here. It reached the old tree verbatim, so VoiceOver met an object
// replacement character in the middle of every sentence with a link.
inline std::string spoken_line(std::string_view line,
                               std::vector<Link>* links = nullptr) {
    const md::Palette palette{};
    const md::Spans spans = md::inline_spans(line, palette);
    if (links != nullptr)
        for (const md::InlineLink& link : spans.links) {
            if (link.off + link.len > spans.visible.size()) continue;
            links->push_back(
                {spans.visible.substr(link.off, link.len), link.url});
        }
    std::string out;
    out.reserve(spans.visible.size());
    const std::string_view box = afterhours::ui::kInlineObjectText;
    std::string_view rest = spans.visible;
    while (true) {
        const std::size_t at = rest.find(box);
        if (at == std::string_view::npos) {
            out += rest;
            break;
        }
        out += rest.substr(0, at);
        rest.remove_prefix(at + box.size());
    }
    return out;
}

namespace detail {

inline std::string_view trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' ||
                          s.front() == '\r'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' ||
                          s.back() == '\r'))
        s.remove_suffix(1);
    return s;
}

inline std::vector<std::string_view> lines_of(std::string_view body) {
    std::vector<std::string_view> lines;
    std::size_t at = 0;
    while (at <= body.size()) {
        const std::size_t nl = body.find('\n', at);
        const std::size_t end =
            nl == std::string_view::npos ? body.size() : nl;
        std::string_view line = body.substr(at, end - at);
        if (line.ends_with("\r")) line.remove_suffix(1);
        lines.push_back(line);
        if (nl == std::string_view::npos) break;
        at = nl + 1;
    }
    return lines;
}

// The renderer draws four heading sizes and leaves the rest as body
// text, because a fifth step would be smaller than the prose. A
// document has no such problem: "#####" still says where it sits, so
// the level survives here even where the paint can't show it.
inline int heading_level(std::string_view line) {
    std::size_t i = 0;
    while (i < line.size() && line[i] == '#') ++i;
    if (i == 0 || i > 6) return 0;
    if (i >= line.size() || line[i] != ' ') return 0;
    if (line.find_first_not_of(' ', i) == std::string_view::npos) return 0;
    return static_cast<int>(i);
}

inline std::string_view heading_text(std::string_view line) {
    std::size_t b = line.find_first_not_of('#');
    if (b == std::string_view::npos) return {};
    b = line.find_first_not_of(' ', b);
    if (b == std::string_view::npos) return {};
    std::size_t e = line.find_last_not_of(" \t");
    while (e > b && line[e] == '#') --e;
    while (e > b && (line[e] == ' ' || line[e] == '\t')) --e;
    return line.substr(b, e - b + 1);
}

inline bool fence(std::string_view line, std::string* lang = nullptr) {
    const std::string_view rest = trimmed(line);
    if (!rest.starts_with("```")) return false;
    if (lang != nullptr) {
        std::string_view word = trimmed(rest.substr(3));
        word = word.substr(0, word.find_first_of(" \t`"));
        *lang = std::string(word);
    }
    return true;
}

// Cells of one table line, honouring an escaped pipe the way the
// table writer spells it. The outer pipes frame the row; they aren't
// empty cells at either end.
inline std::vector<std::string> cells(std::string_view line) {
    std::vector<std::string> out;
    std::string cell;
    bool escaped = false;
    const auto push = [&] {
        out.push_back(spoken_line(trimmed(cell)));
        cell.clear();
    };
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (escaped) {
            cell += c;
            escaped = false;
        } else if (c == '\\' && i + 1 < line.size() && line[i + 1] == '|') {
            escaped = true;
        } else if (c == '|') {
            push();
        } else {
            cell += c;
        }
    }
    push();
    if (!out.empty() && trimmed(line).starts_with("|"))
        out.erase(out.begin());
    if (!out.empty() && trimmed(line).ends_with("|") &&
        !trimmed(line).ends_with("\\|"))
        out.pop_back();
    return out;
}

inline void append_text(std::string& out, std::string_view text) {
    if (text.empty()) return;
    if (!out.empty()) out += "\n";
    out += text;
}

}  // namespace detail

// A rich body: a reply, a delivery, a notice. Blank lines separate
// blocks, and each prose line stands as its own paragraph, which is
// how the window spaces them too.
inline std::vector<Block> parse(std::string_view body) {
    std::vector<Block> out;
    const std::vector<std::string_view> lines = detail::lines_of(body);
    std::size_t i = 0;
    while (i < lines.size()) {
        const std::string_view line = lines[i];
        if (detail::trimmed(line).empty()) {
            ++i;
            continue;
        }

        std::string lang;
        if (detail::fence(line, &lang)) {
            Block block{.kind = Kind::Code, .label = lang};
            ++i;
            // An unclosed fence runs to the end of the body. A reply
            // still arriving can look like that, and the code in it is
            // still code.
            while (i < lines.size() && !detail::fence(lines[i])) {
                detail::append_text(block.text, lines[i]);
                if (lines[i].empty() && !block.text.empty()) block.text += "\n";
                ++i;
            }
            if (i < lines.size()) ++i;  // the closing fence
            while (block.text.ends_with("\n")) block.text.pop_back();
            if (!block.text.empty()) out.push_back(std::move(block));
            continue;
        }

        if (i + 1 < lines.size() && line.find('|') != std::string_view::npos &&
            md_table_ops::is_separator(lines[i + 1])) {
            Block block{.kind = Kind::Table};
            block.rows.push_back(detail::cells(line));
            i += 2;
            while (i < lines.size() && !detail::trimmed(lines[i]).empty() &&
                   lines[i].find('|') != std::string_view::npos) {
                block.rows.push_back(detail::cells(lines[i]));
                ++i;
            }
            out.push_back(std::move(block));
            continue;
        }

        if (const auto image = md_image::parse_line(line)) {
            out.push_back(Block{.kind = Kind::Image,
                                .text = spoken_line(image->alt),
                                .label = image->source});
            ++i;
            continue;
        }

        if (const int level = detail::heading_level(line); level > 0) {
            Block block{.kind = Kind::Heading, .level = level};
            block.text =
                spoken_line(detail::heading_text(line), &block.links);
            if (!block.text.empty()) out.push_back(std::move(block));
            ++i;
            continue;
        }

        const md::Block first = md::classify_block(line);
        if (first.kind == md::BlockKind::Rule) {
            ++i;  // a rule separates; it doesn't say anything
            continue;
        }
        if (first.kind == md::BlockKind::Bullet ||
            first.kind == md::BlockKind::Ordered) {
            Block block{.kind = Kind::List};
            while (i < lines.size()) {
                if (detail::trimmed(lines[i]).empty()) {
                    // A blank line inside a list is spacing. The list
                    // only ends where the next thing isn't an item.
                    std::size_t next = i;
                    while (next < lines.size() &&
                           detail::trimmed(lines[next]).empty())
                        ++next;
                    if (next >= lines.size()) {
                        i = next;
                        break;
                    }
                    const md::BlockKind kind =
                        md::classify_block(lines[next]).kind;
                    if (kind != md::BlockKind::Bullet &&
                        kind != md::BlockKind::Ordered)
                        break;
                    i = next;
                }
                const md::Block item = md::classify_block(lines[i]);
                if (item.kind != md::BlockKind::Bullet &&
                    item.kind != md::BlockKind::Ordered)
                    break;
                Item entry{.marker = item.marker, .level = item.level};
                entry.text = spoken_line(item.text, &entry.links);
                if (!entry.text.empty())
                    block.items.push_back(std::move(entry));
                ++i;
            }
            if (!block.items.empty()) out.push_back(std::move(block));
            continue;
        }
        if (first.kind == md::BlockKind::Quote) {
            Block block{.kind = Kind::Quote};
            while (i < lines.size()) {
                const md::Block quote = md::classify_block(lines[i]);
                if (quote.kind != md::BlockKind::Quote) break;
                detail::append_text(
                    block.text, spoken_line(quote.text, &block.links));
                ++i;
            }
            if (!block.text.empty()) out.push_back(std::move(block));
            continue;
        }

        Block block{.kind = Kind::Paragraph};
        block.text = spoken_line(detail::trimmed(line), &block.links);
        if (!block.text.empty()) out.push_back(std::move(block));
        ++i;
    }
    return out;
}

// A flat body: the reader's own message, which the window draws as one
// plain label with its marks stripped. Blank lines are the only
// paragraph breaks it has, and a pasted log keeps its lines rather
// than becoming a thousand paragraphs nobody can step through.
inline std::vector<Block> parse_plain(std::string_view body) {
    std::vector<Block> out;
    Block current{.kind = Kind::Paragraph};
    const auto flush = [&] {
        if (!current.text.empty()) out.push_back(std::move(current));
        current = Block{.kind = Kind::Paragraph};
    };
    for (const std::string_view line : detail::lines_of(body)) {
        if (detail::trimmed(line).empty()) {
            flush();
            continue;
        }
        detail::append_text(current.text,
                            spoken_line(line, &current.links));
    }
    flush();
    return out;
}

// How much of a row's height a block plausibly owns, in lines. The
// ledger knows a row's frame exactly; nothing retains where each
// paragraph landed inside it, and retaining that would mean the
// renderer keeping a second layout for rows it deliberately didn't
// build labels for. Line counts put a block in the right part of its
// message, which is what a VoiceOver cursor needs from a frame.
inline float line_weight(const Block& block) {
    const auto wrapped = [](std::string_view text) {
        float lines = 0.0f;
        std::size_t at = 0;
        while (at <= text.size()) {
            const std::size_t nl = text.find('\n', at);
            const std::size_t end =
                nl == std::string_view::npos ? text.size() : nl;
            const float chars = static_cast<float>(end - at);
            lines += chars <= 88.0f ? 1.0f : chars / 88.0f;
            if (nl == std::string_view::npos) break;
            at = nl + 1;
        }
        return lines < 1.0f ? 1.0f : lines;
    };
    switch (block.kind) {
        case Kind::Heading: return wrapped(block.text) + 0.6f;
        case Kind::Code: return wrapped(block.text) + 2.0f;
        case Kind::Image: return 8.0f;
        case Kind::Table:
            return static_cast<float>(block.rows.size()) + 0.6f;
        case Kind::List: {
            float lines = 0.0f;
            for (const Item& item : block.items) lines += wrapped(item.text);
            return lines < 1.0f ? 1.0f : lines;
        }
        case Kind::Paragraph:
        case Kind::Quote: return wrapped(block.text) + 0.4f;
    }
    return 1.0f;
}

}  // namespace hanabi::transcript_document
