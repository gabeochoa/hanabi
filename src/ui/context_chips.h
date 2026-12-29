#pragma once

// Inline context chips in the composer: a quote, another thread, a skill
// and a staged file sit in the sentence at the caret, rather than in a
// band above the field or as a raw URL somebody has to read past.
//
// THE DRAFT IS THE MODEL. A chip is a plain-text token in the draft string
// itself, and the composer draws a pill over the token's span:
//
//     [quote:"the retry budget is spent"|why three?]
//     [thread:r5]          (and the bare web URL, and space:<id>)
//     /code-review         (a skill this session's catalog knows)
//     [file:notes.txt]     (a file staged on this draft)
//
// That one decision is what makes the rest honest instead of a second
// store that has to stay in step with the text. Copy and paste carry the
// token, so a chip pastes into another composer as a chip. The history
// walk's stash, the queued-edit stash and the crash-safe draft file all
// hold the same string, so none of them can lose a chip the field showed.
// There is no payload hiding anywhere else, which is also why the secret
// guard needs no special case: it scans the whole draft, token interiors
// included, and a key inside a quote blocks the send exactly like a key
// typed next to it. An encoded or side-table payload would have been a
// way around that guard, so there isn't one.
//
// What the token costs is width. The vendored text area wraps and places
// the caret from the raw string (it has no object runs, afterhours_gaps.md #675), so a chip
// reserves its token's room even when its label is shorter, and a long
// quote flows over lines the way highlighted text does. The drawing maps
// token ranges to label pieces (`pieces`), so a quote that wraps shows
// its words on every line it touches instead of a label and a blank pill.
//
// Editing keeps a chip whole. `reconcile` looks at the one edit the field
// just made: deleting into a chip takes the chip, typing into one lands
// after it, and the caret steps over a chip rather than walking through
// a token it can't see. A quote's comment is the one editable interior,
// because commenting on the quote is the point of having it there; the
// caret lands in the comment when the quote is inserted, and clicking
// the quote puts it back there.
//
// On the wire (`wire_text`) a thread token becomes the thread's canonical
// web URL, for the reasons thread_mention.h already gives: the id is in
// it, the title never is, and the first skill moves to the front as the
// slash words that invoke it, because a slash in the middle of a paragraph
// is not an invocation anybody contracted. The rest goes as written.
//
// Pure: the web base, the known skills and the staged file names come in
// as arguments. A skill nobody vouched for and a file that isn't staged
// here stay ordinary text, so a path like /usr/bin and a pasted reference
// to a file this draft doesn't carry never dress up as chips.

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "thread_mention.h"

namespace hanabi::chips {

enum class Kind { Quote, Thread, Skill, Attachment };

struct Known {
    std::string webBase;
    std::vector<std::string> skills;
    std::vector<std::string> attachments;
};

struct Chip {
    Kind kind = Kind::Quote;
    std::size_t begin = 0;
    std::size_t end = 0;      // one past the token
    std::string value;        // excerpt, thread/space id, skill or file name
    std::string comment;      // quotes only
    bool space = false;       // a Thread chip that names a Space
    // The editable interior of a quote, as draft offsets. commentBegin ==
    // commentEnd is an empty comment, which still has a caret home.
    std::size_t commentBegin = 0;
    std::size_t commentEnd = 0;
    bool hasCommentSlot = false;
    // Where the value itself stands in the draft, for the drawing's
    // identity piece. Zero-width for a thread, whose name isn't in the draft.
    std::size_t valueBegin = 0;
    std::size_t valueEnd = 0;
};

inline bool is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}
inline bool name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
}

// One line, with the token's own punctuation escaped. A quote excerpt
// arrives already bounded and collapsed by reply_quote, but a file name
// and a hand-typed selection haven't been through that.
inline std::string escaped(std::string_view text, char closer) {
    std::string out;
    bool pendingSpace = false;
    for (char c : text) {
        if (is_space(c)) {
            pendingSpace = !out.empty();
            continue;
        }
        if (pendingSpace) {
            out.push_back(' ');
            pendingSpace = false;
        }
        if (c == '\\' || c == closer) out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

inline std::string quote_token(std::string_view excerpt,
                               std::string_view comment = {}) {
    return "[quote:\"" + escaped(excerpt, '"') + "\"|" +
           escaped(comment, ']') + "]";
}
// A short id doesn't reserve the room its title needs on screen, and the
// field wraps from the raw string, so the token may carry non-breaking
// spaces before its bracket. They're room, not information: the wire
// form is the bare URL either way, and a token copied without them still
// reads back, with its label ellipsized to what the id bought.
inline std::string thread_token(std::string_view id, std::size_t pad = 0) {
    std::string out = "[thread:" + std::string(id);
    for (std::size_t i = 0; i < pad; ++i) out += "\xc2\xa0";
    return out + "]";
}
inline std::string file_token(std::string_view name) {
    return "[file:" + escaped(name, ']') + "]";
}

namespace detail {

// Read until `closer`, honouring backslash escapes of the closer and of
// the backslash itself. Answers the unescaped text and the offset of the
// closer, or nothing when the line ends first: a token is one line, so a
// newline inside one is prose that happens to contain brackets.
inline std::optional<std::pair<std::string, std::size_t>> read_until(
    std::string_view s, std::size_t at, char closer) {
    std::string out;
    for (std::size_t i = at; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '\n') return std::nullopt;
        if (c == '\\' && i + 1 < s.size() &&
            (s[i + 1] == '\\' || s[i + 1] == closer)) {
            out.push_back(s[i + 1]);
            ++i;
            continue;
        }
        if (c == closer) return std::pair{out, i};
        out.push_back(c);
    }
    return std::nullopt;
}

inline bool word_edge(std::string_view s, std::size_t at) {
    return at == 0 || is_space(s[at - 1]);
}

inline std::optional<Chip> bracket(std::string_view s, std::size_t at,
                                   const Known& known) {
    const auto opens = [&](std::string_view word) {
        return s.substr(at, word.size()) == word;
    };
    if (opens("[quote:\"")) {
        const std::size_t valueBegin = at + 8;
        const auto excerpt = read_until(s, valueBegin, '"');
        if (!excerpt || excerpt->first.empty()) return std::nullopt;
        Chip chip;
        chip.kind = Kind::Quote;
        chip.begin = at;
        chip.value = excerpt->first;
        chip.valueBegin = valueBegin;
        chip.valueEnd = excerpt->second;
        std::size_t i = excerpt->second + 1;
        if (i < s.size() && s[i] == '|') {
            const auto comment = read_until(s, i + 1, ']');
            if (!comment) return std::nullopt;
            chip.hasCommentSlot = true;
            chip.comment = comment->first;
            chip.commentBegin = i + 1;
            chip.commentEnd = comment->second;
            i = comment->second;
        }
        if (i >= s.size() || s[i] != ']') return std::nullopt;
        chip.end = i + 1;
        if (!chip.hasCommentSlot) chip.commentBegin = chip.commentEnd = i;
        return chip;
    }
    if (opens("[thread:")) {
        std::size_t i = at + 8;
        while (i < s.size() && mention::id_char(s[i])) ++i;
        if (i == at + 8) return std::nullopt;
        const std::size_t idEnd = i;
        while (i + 1 < s.size() && s.substr(i, 2) == "\xc2\xa0") i += 2;
        if (i >= s.size() || s[i] != ']') return std::nullopt;
        Chip chip;
        chip.kind = Kind::Thread;
        chip.begin = at;
        chip.end = i + 1;
        chip.value = std::string(s.substr(at + 8, idEnd - at - 8));
        return chip;
    }
    if (opens("[file:")) {
        const auto name = read_until(s, at + 6, ']');
        if (!name || name->first.empty()) return std::nullopt;
        if (std::find(known.attachments.begin(), known.attachments.end(),
                      name->first) == known.attachments.end())
            return std::nullopt;
        Chip chip;
        chip.kind = Kind::Attachment;
        chip.begin = at;
        chip.end = name->second + 1;
        chip.value = name->first;
        chip.valueBegin = at + 6;
        chip.valueEnd = name->second;
        return chip;
    }
    return std::nullopt;
}

}  // namespace detail

// Every chip in the draft, in draft order, none overlapping another.
inline std::vector<Chip> parse(const std::string& draft, const Known& known) {
    std::vector<Chip> out;
    const std::string_view s(draft);
    // Bare thread URLs first, by address: the scan below asks whether a
    // URL stands where it is, rather than re-deriving what a URL is.
    const std::vector<mention::Found> urls =
        mention::find_threads(draft, known.webBase);
    std::size_t urlAt = 0;
    for (std::size_t i = 0; i < s.size();) {
        while (urlAt < urls.size() && urls[urlAt].off < i) ++urlAt;
        if (urlAt < urls.size() && urls[urlAt].off == i) {
            Chip chip;
            chip.kind = Kind::Thread;
            chip.begin = i;
            chip.end = i + urls[urlAt].len;
            chip.value = urls[urlAt].id;
            out.push_back(std::move(chip));
            i = out.back().end;
            continue;
        }
        if (s[i] == '[' && (i == 0 || !name_char(s[i - 1]))) {
            if (auto chip = detail::bracket(s, i, known)) {
                i = chip->end;
                out.push_back(std::move(*chip));
                continue;
            }
        }
        if (detail::word_edge(s, i) && s.substr(i, 6) == "space:") {
            std::size_t j = i + 6;
            while (j < s.size() && s[j] >= '0' && s[j] <= '9') ++j;
            if (j > i + 6 && (j == s.size() || !name_char(s[j])) &&
                !mention::space_reference(
                     std::string(s.substr(i + 6, j - i - 6)))
                     .empty()) {
                Chip chip;
                chip.kind = Kind::Thread;
                chip.space = true;
                chip.begin = i;
                chip.end = j;
                chip.value = std::string(s.substr(i + 6, j - i - 6));
                out.push_back(std::move(chip));
                i = j;
                continue;
            }
        }
        if (s[i] == '/' && detail::word_edge(s, i)) {
            // Longest known name at this spot, bounded at the far end, so
            // /code-review-x isn't a chip for a skill nobody has.
            const std::string* best = nullptr;
            for (const std::string& name : known.skills) {
                if (name.empty() || s.substr(i + 1, name.size()) != name)
                    continue;
                const std::size_t j = i + 1 + name.size();
                if (j < s.size() && name_char(s[j])) continue;
                if (best == nullptr || name.size() > best->size()) best = &name;
            }
            if (best != nullptr) {
                Chip chip;
                chip.kind = Kind::Skill;
                chip.begin = i;
                chip.end = i + 1 + best->size();
                chip.value = *best;
                chip.valueBegin = i;
                chip.valueEnd = chip.end;
                out.push_back(std::move(chip));
                i = out.back().end;
                continue;
            }
        }
        ++i;
    }
    return out;
}

inline const Chip* at(const std::vector<Chip>& chips, std::size_t offset) {
    for (const Chip& c : chips)
        if (offset >= c.begin && offset < c.end) return &c;
    return nullptr;
}

// Whether the caret may stand at `offset` inside this chip: only in a
// quote's comment, its two edges included.
inline bool editable_at(const Chip& c, std::size_t offset) {
    return c.kind == Kind::Quote && c.hasCommentSlot &&
           offset >= c.commentBegin && offset <= c.commentEnd;
}

// The label, in pieces tied to the draft ranges they stand for. A piece
// whose text is the draft's own (`identity`) can be sliced where a line
// breaks; a substituted piece (the opening curly quote, a thread's name)
// belongs to the line its range starts on.
struct Piece {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::string text;
    bool identity = false;
};

// `threadName` is what the composer resolved for a thread or Space chip
// ("@profiling the disk"), or empty when this client doesn't hold it, in
// which case the chip says its id rather than inventing a name.
inline std::vector<Piece> pieces(const std::string& draft, const Chip& c,
                                 const std::string& threadName = {}) {
    std::vector<Piece> out;
    const auto put = [&](std::size_t b, std::size_t e, std::string text,
                         bool identity = false) {
        if (e > b || !text.empty())
            out.push_back(Piece{b, e, std::move(text), identity});
    };
    switch (c.kind) {
        case Kind::Quote: {
            put(c.begin, c.valueBegin, "\xe2\x80\x9c");
            put(c.valueBegin, c.valueEnd,
                draft.substr(c.valueBegin, c.valueEnd - c.valueBegin), true);
            if (c.hasCommentSlot && !c.comment.empty()) {
                put(c.valueEnd, c.commentBegin, "\xe2\x80\x9d \xc2\xb7 ");
                put(c.commentBegin, c.commentEnd,
                    draft.substr(c.commentBegin,
                                 c.commentEnd - c.commentBegin),
                    true);
                put(c.commentEnd, c.end, "");
            } else {
                put(c.valueEnd, c.end, "\xe2\x80\x9d");
            }
            break;
        }
        case Kind::Thread:
            put(c.begin, c.end,
                threadName.empty() ? "@" + c.value : threadName);
            break;
        case Kind::Skill:
            put(c.begin, c.end, draft.substr(c.begin, c.end - c.begin), true);
            break;
        case Kind::Attachment:
            put(c.begin, c.valueBegin, "");
            put(c.valueBegin, c.valueEnd,
                draft.substr(c.valueBegin, c.valueEnd - c.valueBegin), true);
            put(c.valueEnd, c.end, "");
            break;
    }
    return out;
}

// The words to draw for the part of a chip standing on one visual line.
inline std::string line_text(const std::vector<Piece>& label, std::size_t from,
                             std::size_t to) {
    std::string out;
    for (const Piece& p : label) {
        if (p.end <= from || p.begin >= to) continue;
        if (!p.identity) {
            if (p.begin >= from) out += p.text;
            continue;
        }
        const std::size_t b = std::max(p.begin, from);
        const std::size_t e = std::min(p.end, to);
        // Backslash escapes are the token's, not the reader's.
        std::string raw = p.text.substr(b - p.begin, e - b);
        std::string clean;
        for (std::size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '\\' && i + 1 < raw.size() &&
                (raw[i + 1] == '\\' || raw[i + 1] == '"' || raw[i + 1] == ']'))
                ++i;
            clean.push_back(raw[i]);
        }
        out += clean;
    }
    return out;
}

struct Insertion {
    std::string text;
    std::size_t tokenBegin = 0;
    std::size_t tokenEnd = 0;
};

// A token at the caret, with the spaces a sentence needs around it. A
// caret inside another chip inserts after that chip instead: nesting one
// token in another's interior would spell neither.
inline Insertion insert_at(const std::string& draft, std::size_t caret,
                           const std::string& token, const Known& known) {
    std::size_t at = std::min(caret, draft.size());
    for (const Chip& c : parse(draft, known))
        if (at > c.begin && at < c.end) at = c.end;
    std::string text = draft;
    std::string put = token;
    if (at > 0 && !is_space(text[at - 1])) put = " " + put;
    const std::size_t tokenBegin = at + (put.size() - token.size());
    if (at >= text.size() || !is_space(text[at])) put += " ";
    text.insert(at, put);
    return {text, tokenBegin, tokenBegin + token.size()};
}

// What one edit to the field should have done to the chips in it.
//
// The field edits a string and knows nothing about tokens, so Backspace
// beside a chip would take its closing bracket and leave the token lying
// in the sentence as prose. This reads the edit the field just made --
// the removed range and what replaced it, by common prefix and suffix --
// and widens a removal that bites a chip to the whole chip, while an
// insertion aimed inside a chip lands after it. A quote's comment takes
// ordinary typing, removal included, as long as the edit stays in it.
struct Edit {
    std::string text;
    std::size_t caret = 0;
    bool changed = false;
};

inline Edit reconcile(const std::string& before, const std::string& after,
                      std::size_t caret, const Known& known) {
    if (before == after) return {after, caret, false};
    const std::vector<Chip> chips = parse(before, known);
    if (chips.empty()) return {after, caret, false};
    std::size_t prefix = 0;
    while (prefix < before.size() && prefix < after.size() &&
           before[prefix] == after[prefix])
        ++prefix;
    std::size_t suffix = 0;
    while (suffix < before.size() - prefix &&
           suffix < after.size() - prefix &&
           before[before.size() - 1 - suffix] ==
               after[after.size() - 1 - suffix])
        ++suffix;
    std::size_t removedBegin = prefix;
    std::size_t removedEnd = before.size() - suffix;
    const std::string inserted =
        after.substr(prefix, after.size() - suffix - prefix);
    // A comment edit is ordinary typing.
    for (const Chip& c : chips)
        if (c.kind == Kind::Quote && c.hasCommentSlot &&
            removedBegin >= c.commentBegin && removedEnd <= c.commentEnd)
            return {after, caret, false};
    if (removedBegin == removedEnd) {
        // A pure insertion. Inside a chip it belongs after the chip;
        // anywhere else the field already put it where it goes.
        for (const Chip& c : chips) {
            if (removedBegin <= c.begin || removedBegin >= c.end) continue;
            std::string text = before;
            text.insert(c.end, inserted);
            return {text, c.end + inserted.size(), true};
        }
        return {after, caret, false};
    }
    bool widened = false;
    for (const Chip& c : chips) {
        if (c.end <= removedBegin || c.begin >= removedEnd) continue;
        if (c.begin < removedBegin) {
            removedBegin = c.begin;
            widened = true;
        }
        if (c.end > removedEnd) {
            removedEnd = c.end;
            widened = true;
        }
    }
    if (!widened) return {after, caret, false};
    // The space the insertion put after the chip goes with it, so deleting
    // a chip doesn't leave a double space where the sentence closed over it.
    if (inserted.empty() && removedEnd < before.size() &&
        before[removedEnd] == ' ' && removedBegin > 0 &&
        before[removedBegin - 1] == ' ')
        ++removedEnd;
    std::string text = before.substr(0, removedBegin) + inserted +
                       before.substr(removedEnd);
    return {text, removedBegin + inserted.size(), true};
}

// The caret, stepped out of a chip it may not stand in. Direction comes
// from where the caret was: an arrow that walked into a chip from the
// right lands on its left, which is what makes one press cross it.
inline std::size_t snap_caret(const std::vector<Chip>& chips,
                              std::size_t caret, std::size_t previous) {
    for (const Chip& c : chips) {
        if (caret <= c.begin || caret >= c.end || editable_at(c, caret))
            continue;
        if (previous < caret) return c.end;
        if (previous > caret) return c.begin;
        return caret - c.begin < c.end - caret ? c.begin : c.end;
    }
    return caret;
}

// A selection that bites a chip holds the whole chip, so copying one
// never copies half a token. A selection inside a comment stays as made.
inline std::pair<std::size_t, std::size_t> expand_selection(
    const std::vector<Chip>& chips, std::size_t from, std::size_t to) {
    if (from > to) std::swap(from, to);
    for (const Chip& c : chips) {
        if (c.end <= from || c.begin >= to || from == to) continue;
        if (c.kind == Kind::Quote && c.hasCommentSlot &&
            from >= c.commentBegin && to <= c.commentEnd)
            continue;
        from = std::min(from, c.begin);
        to = std::max(to, c.end);
    }
    return {from, to};
}

// The draft as the server should read it: a thread token becomes the
// thread's canonical URL (never its title), and the first known skill
// moves to the front as the slash words that invoke it. Choosing a skill
// mid-sentence is a composer convenience, not a wire shape anybody
// contracted -- slash words at the start of the input are the invocation
// the server is known to consume, so the rest of the sentence becomes
// their argument rather than the client hoping a slash in the middle of a
// paragraph does something. Any later skill stays readable in that
// argument; one input carries one invocation. With no web base there's
// no URL to spell, so a thread token stays -- it still names the thread
// by id, and inventing a host would be worse.
inline std::string wire_text(const std::string& draft, const Known& known) {
    const std::vector<Chip> chips = parse(draft, known);
    const Chip* skill = nullptr;
    for (const Chip& c : chips)
        if (c.kind == Kind::Skill) { skill = &c; break; }
    std::string out;
    std::size_t at = 0;
    for (const Chip& c : chips) {
        if (&c == skill) {
            out.append(draft, at, c.begin - at);
            at = c.end;
            // The token's own separating space goes with it, so removing
            // it from the middle doesn't leave a double space behind.
            if (!out.empty() && out.back() == ' ' && at < draft.size() &&
                draft[at] == ' ')
                ++at;
            continue;
        }
        if (c.kind != Kind::Thread || c.space) continue;
        const std::string link = mention::link_for(known.webBase, c.value);
        if (link.empty() || draft.substr(c.begin, c.end - c.begin) == link)
            continue;
        out.append(draft, at, c.begin - at);
        out += link;
        at = c.end;
    }
    out.append(draft, at, std::string::npos);
    if (skill == nullptr) return out;
    const std::size_t first = out.find_first_not_of(" \t\n\r");
    if (first == std::string::npos) return "/" + skill->value;
    const std::size_t last = out.find_last_not_of(" \t\n\r");
    return "/" + skill->value + " " + out.substr(first, last - first + 1);
}

// The draft with one staged file's references taken out, for the remove
// control on its attachment chip. A reference to a file that isn't going
// would otherwise stay in the sentence as bracketed prose.
inline std::string without_file(const std::string& draft, const Known& known,
                                const std::string& name) {
    std::string out = draft;
    const auto chips = parse(draft, known);
    for (auto it = chips.rbegin(); it != chips.rend(); ++it) {
        if (it->kind != Kind::Attachment || it->value != name) continue;
        std::size_t from = it->begin;
        std::size_t to = it->end;
        if (to < out.size() && out[to] == ' ' && from > 0 && out[from - 1] == ' ')
            ++to;
        out.erase(from, to - from);
    }
    return out;
}

// The open `$query` the caret stands in, wherever in the draft that is.
// The old picker only read the draft's tail, so going back to add a skill
// to a sentence you'd already finished offered nothing. The `$` must open
// a word and the query may not start with a digit, so a price doesn't
// summon anything; the whole token around the caret is the query, because
// a caret parked inside `$code` still means that word.
struct SkillSpan {
    std::size_t begin = 0;  // the `$`
    std::size_t end = 0;    // one past the query
};
inline std::optional<SkillSpan> skill_span_at(std::string_view draft,
                                              std::size_t caret) {
    caret = std::min(caret, draft.size());
    std::size_t query = caret;
    while (query > 0 && name_char(draft[query - 1])) --query;
    if (query == 0 || draft[query - 1] != '$') return std::nullopt;
    const std::size_t at = query - 1;
    if (!detail::word_edge(draft, at)) return std::nullopt;
    std::size_t end = caret;
    while (end < draft.size() && name_char(draft[end])) ++end;
    if (end - at > 65) return std::nullopt;
    if (end > at + 1 && draft[at + 1] >= '0' && draft[at + 1] <= '9')
        return std::nullopt;
    return SkillSpan{at, end};
}

struct SkillCompletion {
    std::string text;
    std::size_t caret = 0;
};
// The pick replaces the token and keeps everything after it. The caret
// lands where typing should carry on: past the space that already
// separated the token from the rest, before punctuation, and after a
// fresh space at the tail.
inline SkillCompletion skill_completed(std::string_view draft,
                                       const SkillSpan& span,
                                       const std::string& name) {
    const bool tail = span.end >= draft.size();
    std::string text = std::string(draft.substr(0, span.begin)) + "/" + name +
                       (tail ? " " : "") +
                       std::string(draft.substr(span.end));
    std::size_t caret = span.begin + 1 + name.size();
    if (tail || draft[span.end] == ' ') ++caret;
    return {std::move(text), caret};
}

}  // namespace hanabi::chips
