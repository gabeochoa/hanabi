#pragma once

// ---------------------------------------------------------------------------
// The local message index: what search can reach, how hits rank, and what a
// snippet may promise.
//
// One index answers the sidebar, saved views' content questions and the
// search panel, because two corpora are how the sidebar came to match a
// thread on words another surface said were not there. Titles stay with the
// catalog (they are searched even when no transcript text is local); this
// holds message lines, each line keeping WHAT IT IS.
//
// That last part is the honesty rule. The backfill digest keeps tool names,
// input and output beside prose, and find-in-conversation can paint only
// user and assistant text -- tool rows, thinking and deliveries have no
// highlight path. Indexing everything into one flattened string therefore
// promised matches that opened a thread with nothing lit. So a line here
// is You, Agent, Tool, Status, Thinking, Preview or Indexed (an old,
// untagged digest line), `paintable()` names the two find can show, and a
// caller hands a query to find only when the quoted line is one of those.
// A tool hit still finds the thread; it opens at the bottom with a `tool`
// chip on the snippet instead of a find bar saying no matches.
//
// Bounds, from the reference: tokens are lowercased alphanumeric runs of
// at least two characters with non-ASCII words staying whole, one session
// contributes at most 20,000 distinct tokens with prose first (a huge
// thread may lose tool-output words, and the truncation is counted), and
// the in-memory index stops adding conversations at its ceiling while
// already-indexed ones keep updating. Sensitive sessions never enter:
// the service that feeds this refuses them before a line exists, and
// `erase` is how a later refusal removes one.
//
// Pure: no I/O, no app state. ecs/search_index_state.h owns the reading.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../ui/sidebar_query.h"

namespace hanabi::search {

enum class LineKind { You, Agent, Tool, Status, Thinking, Preview, Indexed };

inline bool paintable(LineKind k) {
    return k == LineKind::You || k == LineKind::Agent;
}
// The role chip a snippet wears. Agent prose gets none, the way the
// reference draws it; an untagged old digest says "indexed" rather than
// guessing a role it was never told.
inline std::string_view line_chip(LineKind k) {
    switch (k) {
        case LineKind::You: return "you";
        case LineKind::Agent: return "";
        case LineKind::Tool: return "tool";
        case LineKind::Status: return "status";
        case LineKind::Thinking: return "thinking";
        case LineKind::Preview: return "preview";
        case LineKind::Indexed: return "indexed";
    }
    return "";
}

struct IndexLine {
    LineKind kind = LineKind::Indexed;
    std::string text;
    std::string row_id;  // transcript row, when the source knew one
};

inline constexpr std::size_t kMaxTokensPerSession = 20000;
inline constexpr std::size_t kMaxIndexedSessions = 20000;
inline constexpr std::size_t kSnippetWindow = 120;
inline constexpr std::size_t kSnippetLead = 32;

// Tokens of one text: lowercased alphanumeric runs of at least two
// characters, non-ASCII bytes staying inside their word. Order of first
// appearance, which is what lets prose spend the budget before tool noise.
inline void append_tokens(std::string_view text, std::vector<std::string>& out) {
    std::string current;
    const auto flush = [&] {
        if (current.size() >= 2 ||
            (current.size() == 1 &&
             static_cast<unsigned char>(current[0]) >= 0x80))
            out.push_back(current);
        else if (current.size() > 1)
            out.push_back(current);
        current.clear();
    };
    for (const unsigned char c : text) {
        if (sidebar_query::is_alnum(c))
            current.push_back(c >= 'A' && c <= 'Z'
                                  ? static_cast<char>(c - 'A' + 'a')
                                  : static_cast<char>(c));
        else if (!current.empty())
            flush();
    }
    if (!current.empty()) flush();
}

inline bool word_char(unsigned char c) {
    return sidebar_query::is_alnum(c) || c == '_';
}

// Case-insensitive find of a lowered needle.
inline std::size_t find_ci(std::string_view hay, std::string_view lowered,
                           std::size_t from = 0) {
    if (lowered.empty() || lowered.size() > hay.size()) return std::string_view::npos;
    for (std::size_t i = from; i + lowered.size() <= hay.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < lowered.size() && ok; ++j) {
            unsigned char c = static_cast<unsigned char>(hay[i + j]);
            if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
            ok = c == static_cast<unsigned char>(lowered[j]);
        }
        if (ok) return i;
    }
    return std::string_view::npos;
}

// The whole needle at a word start. A needle starting with punctuation can
// match anywhere, because there is no word start to stand on.
inline std::size_t find_word_start(std::string_view hay,
                                   std::string_view lowered) {
    if (lowered.empty()) return std::string_view::npos;
    if (!word_char(static_cast<unsigned char>(lowered[0])))
        return find_ci(hay, lowered);
    for (std::size_t at = find_ci(hay, lowered); at != std::string_view::npos;
         at = find_ci(hay, lowered, at + 1))
        if (at == 0 || !word_char(static_cast<unsigned char>(hay[at - 1])))
            return at;
    return std::string_view::npos;
}

// The whole free text verbatim with word boundaries; the end boundary
// drops while typing, or a phrase would stop being exact on every keystroke
// that grows its last word.
inline bool has_phrase(std::string_view hay, const sidebar_query::Query& q) {
    const std::string needle = sidebar_query::lowered_str(q.text);
    if (needle.empty()) return false;
    for (std::size_t at = find_word_start(hay, needle);
         at != std::string_view::npos;
         at = find_ci(hay, needle, at + 1)) {
        if (at > 0 && word_char(static_cast<unsigned char>(hay[at - 1])) &&
            word_char(static_cast<unsigned char>(needle[0])))
            continue;
        const std::size_t end = at + needle.size();
        if (q.last_term_prefix || end >= hay.size() ||
            !word_char(static_cast<unsigned char>(hay[end])))
            return true;
    }
    return false;
}

// Title admission: the needle is the whole free text, not each term. Live
// rows need it at a word start; archived and cold rows may match anywhere
// when the needle is at least four characters.
inline bool title_admits(std::string_view title, const sidebar_query::Query& q,
                         bool archived) {
    if (q.text.empty()) return true;
    const std::string needle = sidebar_query::lowered_str(q.text);
    if (find_word_start(title, needle) != std::string_view::npos) return true;
    return archived && needle.size() >= 4 &&
           find_ci(title, needle) != std::string_view::npos;
}

struct Snippet {
    std::string text;
    LineKind kind = LineKind::Indexed;
    std::string row_id;
    int more = 0;  // other matching lines in this thread
    [[nodiscard]] bool paintable_line() const { return paintable(kind); }
    [[nodiscard]] std::string more_line() const {
        if (more <= 0) return {};
        return (more > 9 ? std::string("9+") : std::to_string(more)) +
               " more in this thread";
    }
};

struct IndexDoc {
    std::vector<IndexLine> lines;
    std::unordered_set<std::string> tokens;
    bool truncated = false;
    bool content = false;  // real message lines, not a preview alone
    bool has_link = false;
    bool has_diff = false;
    bool has_knot = false;
    bool has_code = false;
    bool has_status = false;
    std::size_t bytes = 0;
};

inline bool looks_like_diff(std::string_view s) {
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != 'D' && s[i] != 'd') continue;
        if (i > 0 && word_char(static_cast<unsigned char>(s[i - 1]))) continue;
        std::size_t j = i + 1;
        while (j < s.size() && s[j] >= '0' && s[j] <= '9') ++j;
        if (j - i - 1 >= 6) return true;
    }
    return false;
}
inline bool looks_like_knot(std::string_view s) {
    const std::string low = sidebar_query::lowered_str(s);
    for (std::size_t at = low.find("kt-"); at != std::string::npos;
         at = low.find("kt-", at + 1)) {
        std::size_t j = at + 3;
        while (j < low.size() &&
               ((low[j] >= 'a' && low[j] <= 'z') || (low[j] >= '0' && low[j] <= '9')))
            ++j;
        if (j - at - 3 >= 4) return true;
    }
    return false;
}

class MessageIndex {
  public:
    // Replace one session's lines. False when the ceiling refuses a NEW
    // conversation; one already indexed always updates.
    bool put(const std::string& id, std::vector<IndexLine> lines) {
        const bool known = docs_.count(id) != 0;
        if (!known && docs_.size() >= kMaxIndexedSessions) {
            ceiling_ = true;
            return false;
        }
        IndexDoc doc;
        doc.lines = std::move(lines);
        // Prose spends the token budget first, then status, then tools.
        const auto rank = [](LineKind k) {
            return k == LineKind::Tool ? 2
                   : (k == LineKind::You || k == LineKind::Agent) ? 0
                                                                   : 1;
        };
        std::vector<std::size_t> order(doc.lines.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            return rank(doc.lines[a].kind) < rank(doc.lines[b].kind);
        });
        std::vector<std::string> found;
        for (const std::size_t i : order) {
            const IndexLine& line = doc.lines[i];
            doc.bytes += line.text.size();
            if (line.kind != LineKind::Preview) doc.content = true;
            if (line.kind == LineKind::Status) doc.has_status = true;
            if (find_ci(line.text, "http://") != std::string_view::npos ||
                find_ci(line.text, "https://") != std::string_view::npos)
                doc.has_link = true;
            if (!doc.has_diff && looks_like_diff(line.text)) doc.has_diff = true;
            if (!doc.has_knot && looks_like_knot(line.text)) doc.has_knot = true;
            if (line.text.find('`') != std::string::npos) doc.has_code = true;
            found.clear();
            append_tokens(line.text, found);
            for (std::string& t : found) {
                if (doc.tokens.count(t)) continue;
                if (doc.tokens.size() >= kMaxTokensPerSession) {
                    doc.truncated = true;
                    continue;
                }
                doc.tokens.insert(std::move(t));
            }
        }
        docs_[id] = std::move(doc);
        ++version_;
        return true;
    }

    void erase(const std::string& id) { if (docs_.erase(id)) ++version_; }
    [[nodiscard]] std::uint64_t version() const { return version_; }
    [[nodiscard]] const IndexDoc* doc(const std::string& id) const {
        const auto it = docs_.find(id);
        return it == docs_.end() ? nullptr : &it->second;
    }
    [[nodiscard]] std::size_t size() const { return docs_.size(); }
    [[nodiscard]] bool at_ceiling() const { return ceiling_; }
    [[nodiscard]] std::size_t content_docs() const {
        std::size_t n = 0;
        for (const auto& [id, d] : docs_)
            if (d.content) ++n;
        return n;
    }
    [[nodiscard]] std::size_t truncated_docs() const {
        std::size_t n = 0;
        for (const auto& [id, d] : docs_)
            if (d.truncated) ++n;
        return n;
    }
    [[nodiscard]] std::size_t bytes() const {
        std::size_t n = 0;
        for (const auto& [id, d] : docs_) n += d.bytes;
        return n;
    }

    // Free content terms AND across the whole session; the last term may
    // prefix-match while typing. An empty term list matches nothing here,
    // because title admission is the other door and "everything" is not a
    // content hit.
    [[nodiscard]] bool matches(const std::string& id,
                               const sidebar_query::Query& q) const {
        const IndexDoc* d = doc(id);
        if (d == nullptr || q.terms.empty()) return false;
        for (std::size_t i = 0; i < q.terms.size(); ++i) {
            const std::string& term = q.terms[i];
            const bool last = i + 1 == q.terms.size();
            if (d->tokens.count(term)) continue;
            if (!(last && q.last_term_prefix)) return false;
            bool any = false;
            for (const std::string& t : d->tokens)
                if (t.size() > term.size() && t.compare(0, term.size(), term) == 0) {
                    any = true;
                    break;
                }
            if (!any) return false;
        }
        return true;
    }

    // The four content tiers, best first: whole phrase in the title, whole
    // phrase in one body text, title word-start hit, then the remaining
    // body and index hits. Recency orders inside a tier, at the caller.
    [[nodiscard]] int tier(const std::string& id, std::string_view title,
                           const sidebar_query::Query& q) const {
        if (q.text.empty()) return 3;
        if (has_phrase(title, q)) return 0;
        if (const IndexDoc* d = doc(id)) {
            for (const IndexLine& line : d->lines)
                if (line.kind != LineKind::Preview && has_phrase(line.text, q))
                    return 1;
        }
        const std::string needle = sidebar_query::lowered_str(q.text);
        if (find_word_start(title, needle) != std::string_view::npos) return 2;
        return 3;
    }

    // The line to quote: the newest line carrying the whole query, then
    // the newest line with the anchor term as a whole word, then the
    // newest prefix hit. Real lines outrank a preview, which is a summary
    // of a line rather than the line. The window is 120 characters with 32
    // of leading context when cut.
    [[nodiscard]] std::optional<Snippet> snippet(
        const std::string& id, const sidebar_query::Query& q) const {
        const IndexDoc* d = doc(id);
        if (d == nullptr || q.text.empty()) return std::nullopt;
        const std::string anchor =
            q.terms.empty() ? sidebar_query::lowered_str(q.text) : q.terms.front();
        int matching = 0;
        const IndexLine* best = nullptr;
        int best_score = 99;
        std::size_t best_at = 0;
        for (const IndexLine& line : d->lines) {
            const std::size_t anchor_at = find_ci(line.text, anchor);
            const bool whole = has_phrase(line.text, q);
            if (anchor_at == std::string_view::npos && !whole) continue;
            ++matching;
            const std::size_t word_at = find_word_start(line.text, anchor);
            // Lower is better. Newest wins inside one score because the
            // walk is oldest-first and an equal score replaces.
            int score = whole ? 0 : (word_at != std::string_view::npos ? 1 : 2);
            if (line.kind == LineKind::Preview) score += 3;
            if (score <= best_score) {
                best_score = score;
                best = &line;
                best_at = whole ? find_ci(line.text, sidebar_query::lowered_str(q.text))
                                : (word_at != std::string_view::npos ? word_at
                                                                     : anchor_at);
                if (best_at == std::string_view::npos) best_at = 0;
            }
        }
        if (best == nullptr) return std::nullopt;
        Snippet out;
        out.kind = best->kind;
        out.row_id = best->row_id;
        out.more = matching > 0 ? matching - 1 : 0;
        out.text = window(best->text, best_at);
        return out;
    }

    // Every matching line, newest first, for a hit the reader expanded.
    [[nodiscard]] std::vector<Snippet> matching_lines(
        const std::string& id, const sidebar_query::Query& q,
        std::size_t cap = 8) const {
        std::vector<Snippet> out;
        const IndexDoc* d = doc(id);
        if (d == nullptr || q.terms.empty()) return out;
        for (auto it = d->lines.rbegin(); it != d->lines.rend() && out.size() < cap;
             ++it) {
            const std::size_t at = find_ci(it->text, q.terms.front());
            if (at == std::string_view::npos) continue;
            out.push_back({window(it->text, at), it->kind, it->row_id, 0});
        }
        return out;
    }

    static std::string window(std::string_view text, std::size_t at) {
        std::size_t begin = at > kSnippetLead ? at - kSnippetLead : 0;
        std::size_t end = std::min(text.size(), begin + kSnippetWindow);
        if (end == text.size() && end > kSnippetWindow)
            begin = std::min(begin, end - kSnippetWindow);
        if (begin > 0) {
            const std::size_t sp = text.find_first_of(" \t\n", begin);
            if (sp != std::string_view::npos && sp < at) begin = sp + 1;
        }
        if (end < text.size()) {
            const std::size_t sp = text.find_last_of(" \t\n", end);
            if (sp != std::string_view::npos && sp > at) end = sp;
        }
        std::string out;
        if (begin > 0) out += "\xe2\x80\xa6";
        for (std::size_t i = begin; i < end; ++i) {
            const char c = text[i];
            out.push_back(c == '\n' || c == '\r' || c == '\t' ? ' ' : c);
        }
        if (end < text.size()) out += "\xe2\x80\xa6";
        return out;
    }

  private:
    std::unordered_map<std::string, IndexDoc> docs_;
    std::uint64_t version_ = 0;
    bool ceiling_ = false;
};


// --- The digest line format -------------------------------------------------
//
// One line a message, tagged with what it is and the transcript row it came
// from when the journal knew one. Newlines inside a message become spaces:
// a snippet is one line either way, and a multi-line message split across
// digest lines would lose its tag on every line but the first. An untagged
// line is an older digest's, read as Indexed -- searchable, quoted with an
// "indexed" chip, and never handed to find as a promise.
inline std::string_view line_kind_name(LineKind k) {
    switch (k) {
        case LineKind::You: return "you";
        case LineKind::Agent: return "agent";
        case LineKind::Tool: return "tool";
        case LineKind::Status: return "status";
        case LineKind::Thinking: return "thinking";
        case LineKind::Preview: return "preview";
        case LineKind::Indexed: return "indexed";
    }
    return "indexed";
}
inline std::string encode_digest_line(LineKind kind, std::string_view text,
                                      std::string_view row_id = {}) {
    std::string out = "\x1f";
    out += line_kind_name(kind);
    out += '\x1f';
    out += row_id;
    out += '\x1f';
    for (const char c : text)
        out.push_back(c == '\n' || c == '\r' || c == '\x1f' ? ' ' : c);
    return out;
}
inline std::vector<IndexLine> decode_digest(std::string_view text) {
    std::vector<IndexLine> out;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string_view::npos) end = text.size();
        const std::string_view line = text.substr(at, end - at);
        at = end + 1;
        if (line.empty()) continue;
        if (line[0] != '\x1f') {
            out.push_back({LineKind::Indexed, std::string(line), ""});
            continue;
        }
        const std::size_t a = line.find('\x1f', 1);
        const std::size_t b =
            a == std::string_view::npos ? a : line.find('\x1f', a + 1);
        if (b == std::string_view::npos) {
            out.push_back({LineKind::Indexed, std::string(line.substr(1)), ""});
            continue;
        }
        const std::string_view name = line.substr(1, a - 1);
        LineKind kind = LineKind::Indexed;
        for (const LineKind k : {LineKind::You, LineKind::Agent, LineKind::Tool,
                                 LineKind::Status, LineKind::Thinking,
                                 LineKind::Preview})
            if (line_kind_name(k) == name) kind = k;
        out.push_back({kind, std::string(line.substr(b + 1)),
                       std::string(line.substr(a + 1, b - a - 1))});
    }
    return out;
}

}  // namespace hanabi::search
