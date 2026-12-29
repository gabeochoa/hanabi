#pragma once

// The markdown manners a composer owes the person typing in it.
//
// The field itself is a plain text area, and plain is right for the text:
// what gets sent is the markdown somebody wrote, byte for byte, with no
// document model in between to lose a marker or renumber a list behind
// their back. What plain shouldn't mean is that the person maintains the
// structure by hand. Return inside a list item writes the next item at
// the same depth, Return on the empty item that follows leaves the list,
// Tab and Shift-Tab move items in and out, a fence opened with Return
// closes itself, and typing a marker over a selection wraps the words
// instead of replacing them.
//
// Everything here is a pure function over the draft, the caret and the
// selection anchor, all of them byte offsets. The composer applies the
// answer when the widget has made the ordinary edit and only then, so
// undo keeps the snapshot the widget pushed before the keystroke: one
// press, one undo step, and no intermediate state a person could land on.

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hanabi::composer_editing {

struct Edit {
    std::string text;
    std::size_t caret = 0;
    std::optional<std::size_t> anchor;
};

inline std::size_t line_start(std::string_view text, std::size_t at) {
    at = std::min(at, text.size());
    if (at == 0) return 0;
    const std::size_t nl = text.rfind('\n', at - 1);
    return nl == std::string_view::npos ? 0 : nl + 1;
}

inline std::size_t line_end(std::string_view text, std::size_t at) {
    at = std::min(at, text.size());
    const std::size_t nl = text.find('\n', at);
    return nl == std::string_view::npos ? text.size() : nl;
}

inline bool blank(std::string_view line) {
    return line.find_first_not_of(" \t") == std::string_view::npos;
}

// One fenced-code delimiter, as a line spells it. The indent can run
// deep because a fence inside a list item sits under the item, and the
// composer shouldn't stop recognising code at the depth where people
// actually paste it.
struct Fence {
    std::string indent;
    char mark = 0;          // '`' or '~'
    std::size_t count = 0;  // three or more
    bool bare = false;      // nothing after the marks but space
};

inline std::optional<Fence> fence_of(std::string_view line) {
    std::size_t at = 0;
    while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) ++at;
    if (at >= line.size() || (line[at] != '`' && line[at] != '~'))
        return std::nullopt;
    Fence out;
    out.indent = std::string(line.substr(0, at));
    out.mark = line[at];
    while (at < line.size() && line[at] == out.mark) {
        ++at;
        ++out.count;
    }
    if (out.count < 3) return std::nullopt;
    const std::string_view rest = line.substr(at);
    // A backtick in the info string is inline code in a paragraph, not a
    // fence; tildes carry no such rule.
    if (out.mark == '`' && rest.find('`') != std::string_view::npos)
        return std::nullopt;
    out.bare = blank(rest);
    return out;
}

inline bool closes(const Fence& line, const Fence& open) {
    return line.mark == open.mark && line.count >= open.count && line.bare;
}

// The fence still open at the start of the line holding `at`, if any.
inline std::optional<Fence> open_fence_before(std::string_view text,
                                              std::size_t at) {
    const std::size_t stop = line_start(text, at);
    std::optional<Fence> open;
    for (std::size_t start = 0; start < stop;) {
        const std::size_t end = line_end(text, start);
        if (const auto fence = fence_of(text.substr(start, end - start))) {
            if (!open) open = fence;
            else if (closes(*fence, *open)) open.reset();
        }
        start = end + 1;
    }
    return open;
}

// One list item's prefix. `content` is where the words begin, counted
// from the line's start, and the marker keeps the person's own spelling:
// a list written with `*` and `)` doesn't turn into `-` and `.` one
// Return at a time.
struct Item {
    std::string indent;
    char bullet = 0;              // 0 when ordered
    long long number = 0;
    char delimiter = 0;           // '.' or ')'
    std::string spaces;           // between the marker and the words
    bool task = false;
    std::size_t content = 0;
};

inline std::optional<Item> item_of(std::string_view line) {
    Item out;
    std::size_t at = 0;
    while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) ++at;
    out.indent = std::string(line.substr(0, at));
    if (at < line.size() &&
        (line[at] == '-' || line[at] == '*' || line[at] == '+')) {
        out.bullet = line[at++];
    } else {
        const std::size_t digits = at;
        while (at < line.size() && line[at] >= '0' && line[at] <= '9' &&
               at - digits < 9)
            ++at;
        if (at == digits || at >= line.size() ||
            (line[at] != '.' && line[at] != ')'))
            return std::nullopt;
        for (std::size_t k = digits; k < at; ++k)
            out.number = out.number * 10 + (line[k] - '0');
        out.delimiter = line[at++];
    }
    const std::size_t gap = at;
    while (at < line.size() && line[at] == ' ') ++at;
    // No gap is a hyphenated word or a decimal; a wide one is indented
    // code after a marker, and neither should start continuing itself.
    if (at == gap || at - gap > 4) return std::nullopt;
    out.spaces = std::string(line.substr(gap, at - gap));
    if (line.substr(at, 2) == "[ " || line.substr(at, 2) == "[x" ||
        line.substr(at, 2) == "[X") {
        if (line.size() >= at + 4 && line[at + 2] == ']' &&
            line[at + 3] == ' ') {
            out.task = true;
            at += 4;
        }
    }
    out.content = at;
    return out;
}

inline std::string marker_of(const Item& item, long long number) {
    std::string out = item.bullet
                          ? std::string(1, item.bullet)
                          : std::to_string(number) + item.delimiter;
    out += item.spaces;
    if (item.task) out += "[ ] ";
    return out;
}

// One level of indent taken off, or nothing when the line is already at
// the margin. A tab is a level; so are two spaces, and a lone space goes
// too rather than leaving a level nobody can see.
inline std::size_t one_level(std::string_view indent) {
    if (indent.empty()) return 0;
    if (indent.back() == '\t') return 1;
    std::size_t spaces = 0;
    while (spaces < indent.size() && spaces < 2 &&
           indent[indent.size() - 1 - spaces] == ' ')
        ++spaces;
    return spaces;
}

// The ordered items after the one just split, renumbered from the new
// item. Splitting 1 in a list of three used to leave 1, 2, 2, 3, which
// markdown renders as four items and a person reads as a mistake.
// Nested lines and blank lines ride along untouched; anything at or
// outside this depth that isn't the next ordered item ends the list,
// because a number after a paragraph is the person's to choose.
inline void renumber_after(std::string& text, std::size_t from,
                           const Item& item, long long next) {
    for (std::size_t start = from; start <= text.size();) {
        const std::size_t end = line_end(text, start);
        const std::string_view line =
            std::string_view(text).substr(start, end - start);
        if (!blank(line)) {
            const auto found = item_of(line);
            const std::string_view indent =
                line.substr(0, line.find_first_not_of(" \t"));
            if (found && found->indent == item.indent && !found->bullet &&
                found->delimiter == item.delimiter) {
                const std::string before = std::to_string(found->number);
                const std::string after = std::to_string(next++);
                text.replace(start + found->indent.size(), before.size(),
                             after);
            } else if (indent.size() <= item.indent.size()) {
                return;
            }
        }
        if (end >= text.size()) return;
        start = line_end(text, start) + 1;
    }
}

// What Return means where the caret is, beyond a newline. The selection
// is the range the widget would have deleted first, so breaking a line
// with words selected answers for the text that remains. Nothing means
// the ordinary newline was the whole story.
inline std::optional<Edit> newline(const std::string& draft,
                                   std::size_t from, std::size_t to) {
    from = std::min(from, draft.size());
    to = std::clamp(to, from, draft.size());
    std::string text = draft.substr(0, from) + draft.substr(to);
    const std::size_t caret = from;
    const std::size_t start = line_start(text, caret);
    const std::size_t end = line_end(text, caret);
    const std::string_view line =
        std::string_view(text).substr(start, end - start);

    // Code first, because a list marker inside a fence is code that
    // happens to start with a dash. Return there keeps the line's
    // indent, which is the one kindness code wants, and the closing
    // fence breaks ordinarily so leaving the block stays obvious.
    if (const auto open = open_fence_before(text, caret)) {
        if (const auto fence = fence_of(line); fence && closes(*fence, *open))
            return std::nullopt;
        std::size_t indent = 0;
        while (indent < line.size() &&
               (line[indent] == ' ' || line[indent] == '\t'))
            ++indent;
        indent = std::min(indent, caret - start);
        if (indent == 0) return std::nullopt;
        const std::string kept(line.substr(0, indent));
        text.insert(caret, "\n" + kept);
        return Edit{text, caret + 1 + kept.size(), std::nullopt};
    }

    // A fence the person just opened, with the caret at the end of its
    // line: give it its closing fence and put the caret between them. A
    // block that's already closed further down doesn't need a second
    // ending, and text below an unclosed fence was code until now, so
    // closing above it is what the person just asked for.
    if (const auto fence = fence_of(line); fence && caret == end) {
        for (std::size_t at = end + 1; at <= text.size() && end < text.size();) {
            const std::size_t stop = line_end(text, at);
            if (const auto later =
                    fence_of(std::string_view(text).substr(at, stop - at));
                later && closes(*later, *fence))
                return std::nullopt;
            if (stop >= text.size()) break;
            at = stop + 1;
        }
        const std::string marks(fence->count, fence->mark);
        text.insert(caret, "\n" + fence->indent + "\n" + fence->indent + marks);
        return Edit{text, caret + 1 + fence->indent.size(), std::nullopt};
    }

    const auto item = item_of(line);
    if (!item || caret < start + item->content) return std::nullopt;
    if (blank(line.substr(std::min(item->content, line.size())))) {
        // Return on an empty item steps back instead of writing another
        // empty one: a nested item comes out a level, and the outermost
        // leaves the list where it stands.
        const std::size_t level = one_level(item->indent);
        if (level > 0) {
            text.erase(start + item->indent.size() - level, level);
            return Edit{text, start + item->content - level, std::nullopt};
        }
        text.erase(start, item->content);
        return Edit{text, start, std::nullopt};
    }
    const long long number = item->number + 1;
    const std::string prefix = "\n" + item->indent + marker_of(*item, number);
    text.insert(caret, prefix);
    const std::size_t landed = caret + prefix.size();
    if (!item->bullet) {
        const std::size_t split_end = line_end(text, landed);
        if (split_end < text.size())
            renumber_after(text, split_end + 1, *item, number + 1);
    }
    return Edit{text, landed, std::nullopt};
}

// Tab and Shift-Tab, claimed only where they mean something. A list item
// nests, code indents, and a selection moves every line it touches;
// anywhere else Tab still walks the focus, because taking it from the
// whole composer would cost the keyboard its way out.
inline std::optional<Edit> indent(const std::string& draft,
                                  std::size_t caret,
                                  std::optional<std::size_t> anchor,
                                  bool outdent) {
    caret = std::min(caret, draft.size());
    if (anchor) anchor = std::min(*anchor, draft.size());
    const std::size_t from = anchor ? std::min(caret, *anchor) : caret;
    std::size_t to = anchor ? std::max(caret, *anchor) : caret;
    // A selection ending at a line's start doesn't touch that line.
    if (to > from && to == line_start(draft, to)) --to;

    std::vector<std::pair<std::size_t, std::size_t>> lines;
    for (std::size_t start = line_start(draft, from);;) {
        const std::size_t end = line_end(draft, start);
        lines.emplace_back(start, end);
        if (end >= draft.size() || end >= to) break;
        start = end + 1;
    }
    const auto in_code = [&](std::size_t start) {
        if (open_fence_before(draft, start)) return true;
        // The opening fence itself indents with its block.
        return fence_of(std::string_view(draft).substr(
                            start, line_end(draft, start) - start))
            .has_value();
    };
    bool any = false;
    for (const auto& [start, end] : lines) {
        const std::string_view line =
            std::string_view(draft).substr(start, end - start);
        if (blank(line) && lines.size() > 1) continue;
        if (!item_of(line) && !in_code(start)) return std::nullopt;
        any = true;
    }
    if (!any) return std::nullopt;

    // One caret in code, no selection: Tab writes the spaces where the
    // caret is, the way it does in an editor. A list item still nests
    // whole, wherever in it the caret sits.
    if (!outdent && lines.size() == 1 && from == to &&
        !item_of(std::string_view(draft).substr(lines[0].first,
                                                lines[0].second -
                                                    lines[0].first)) &&
        open_fence_before(draft, caret)) {
        std::string text = draft;
        text.insert(caret, "  ");
        return Edit{text, caret + 2, std::nullopt};
    }

    std::string text = draft;
    std::vector<std::pair<std::size_t, long long>> moves;
    for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
        const std::string_view line =
            std::string_view(draft).substr(it->first, it->second - it->first);
        if (blank(line)) continue;
        if (outdent) {
            std::size_t indent = 0;
            while (indent < line.size() &&
                   (line[indent] == ' ' || line[indent] == '\t'))
                ++indent;
            const std::size_t level = one_level(line.substr(0, indent));
            if (level == 0) continue;
            text.erase(it->first + indent - level, level);
            moves.emplace_back(it->first, -static_cast<long long>(level));
        } else {
            text.insert(it->first, "  ");
            moves.emplace_back(it->first, 2);
        }
    }
    if (moves.empty()) return std::nullopt;
    const auto shifted = [&](std::size_t at) {
        long long out = static_cast<long long>(at);
        for (const auto& [start, delta] : moves) {
            if (at <= start) continue;
            out += delta;
            if (delta < 0)
                out = std::max(out, static_cast<long long>(start));
        }
        return static_cast<std::size_t>(
            std::clamp<long long>(out, 0, static_cast<long long>(text.size())));
    };
    Edit out{text, shifted(caret), anchor};
    if (out.anchor) out.anchor = shifted(*out.anchor);
    if (out.anchor && *out.anchor == out.caret) out.anchor.reset();
    return out;
}

// The pairs typing can wrap a selection in. Emphasis stacks, so a second
// `*` over the still-selected words makes them bold rather than undoing
// the italic the person just asked for.
inline std::optional<std::pair<std::string, std::string>> pair_of(char typed) {
    switch (typed) {
        case '*': case '_': case '`': case '~': case '"': case '\'':
            return std::pair{std::string(1, typed), std::string(1, typed)};
        case '(': return std::pair{std::string("("), std::string(")")};
        case '[': return std::pair{std::string("["), std::string("]")};
        case '{': return std::pair{std::string("{"), std::string("}")};
        case '<': return std::pair{std::string("<"), std::string(">")};
        default: return std::nullopt;
    }
}

// A selection wrapped in what was typed over it, still selected, with
// the caret on the end it was on. Several lines and a backtick make a
// fenced block instead, since inline code across paragraphs isn't a
// thing anybody means.
inline std::optional<Edit> wrap(const std::string& draft, std::size_t caret,
                                std::size_t anchor, char typed) {
    caret = std::min(caret, draft.size());
    anchor = std::min(anchor, draft.size());
    const std::size_t from = std::min(caret, anchor);
    const std::size_t to = std::max(caret, anchor);
    if (from == to) return std::nullopt;
    const auto pair = pair_of(typed);
    if (!pair) return std::nullopt;
    const std::string chosen = draft.substr(from, to - from);
    std::string before = pair->first;
    std::string after = pair->second;
    if (typed == '`' && chosen.find('\n') != std::string::npos) {
        before = (from == line_start(draft, from) ? "" : "\n") +
                 std::string("```\n");
        after = (chosen.back() == '\n' ? "" : "\n") + std::string("```") +
                (to == line_end(draft, to) ? "" : "\n");
    }
    std::string text =
        draft.substr(0, from) + before + chosen + after + draft.substr(to);
    const std::size_t kept_from = from + before.size();
    const std::size_t kept_to = kept_from + chosen.size();
    return Edit{text, caret <= anchor ? kept_from : kept_to,
                caret <= anchor ? kept_to : kept_from};
}

}  // namespace hanabi::composer_editing
