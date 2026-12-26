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
// the in-memory index stops adding conversations at the reader's ceiling
// while already-indexed ones keep updating. Sensitive sessions never enter:
// the service that feeds this refuses them before a line exists, and
// `erase` is how a later refusal removes one.
//
// The lines themselves mostly aren't here any more. A digest already
// sits on disk in exactly the tagged form a snippet needs, so keeping a
// second copy in RAM beside a hash set of token strings was the app's
// largest holder by far: 3,592 digests retained 245,887,606 bytes of
// text, and an accounted 256 MiB ceiling still admitted only about
// 1,380 of 3,584 queued conversations at the measured shape
// (docs/perf/RAM.md). What stays resident is the part a query walks for
// every row -- one shared token dictionary and a sorted run of 32-bit
// token ids a conversation -- while a spilled conversation's lines come
// back through the feeder's provider only when a hit needs ranking or
// quoting, into a cache of a few conversations. Previews and transcripts
// a pane already holds stay resident: they're small, and the mock has no
// disk copy to spill to.
//
// Bytes are still the real ceiling, because a vocabulary and its
// postings grow with the cache even though the text doesn't. One session
// indexes at most 1 MiB of lines, prose and the newest lines first, and
// admission stops at an accounted ceiling that charges for the
// dictionary, the postings and whatever lines stayed resident. The
// feeder queues open and recent conversations first, so what fits is
// what a reader is likeliest to search.
//
// No I/O of its own and no app state: ecs/search_index_state.h owns the
// reading, and hands this a provider for the lines it spilled.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstring>
#include <cstddef>
#include <functional>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../message_index_limits.h"
#include "../core/sidebar_query.h"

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
// Accounted bytes, not text bytes: see accounted_of below. The reader
// can choose another ceiling (message_index_limits.h); this is the one
// an index nobody has sized starts with, and it is exactly the fixed
// ceiling the index had before the choice existed.
inline constexpr std::size_t kMaxIndexBytes =
    static_cast<std::size_t>(hanabi::message_index_limits::kDefaultBytes);
inline constexpr std::size_t kMaxLineBytesPerSession = 1024u * 1024;
inline constexpr std::size_t kMaxLineBytes = 64u * 1024;
inline constexpr std::size_t kMaxPreviewBytes = 4u * 1024;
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

// The same tokens, with whether each stood at a word start and ended
// cleanly. Ranking a one-word query needs exactly those two facts, and
// without them a spilled index would read thousands of digests to learn
// what its postings could have said.
inline void append_tokens_flagged(
    std::string_view text,
    std::vector<std::pair<std::string, std::uint8_t>>& out) {
    const auto word = [](unsigned char c) {
        return sidebar_query::is_alnum(c) || c == '_';
    };
    std::size_t i = 0;
    while (i < text.size()) {
        if (!sidebar_query::is_alnum(static_cast<unsigned char>(text[i]))) { ++i; continue; }
        const std::size_t begin = i;
        std::string token;
        while (i < text.size() &&
               sidebar_query::is_alnum(static_cast<unsigned char>(text[i]))) {
            const unsigned char c = static_cast<unsigned char>(text[i++]);
            token.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a')
                                                  : static_cast<char>(c));
        }
        if (token.size() < 2 &&
            !(token.size() == 1 && static_cast<unsigned char>(token[0]) >= 0x80))
            continue;
        std::uint8_t flags = 0;
        if (begin == 0 || !word(static_cast<unsigned char>(text[begin - 1]))) flags |= 1;
        if (i >= text.size() || !word(static_cast<unsigned char>(text[i]))) flags |= 2;
        out.emplace_back(std::move(token), flags);
    }
}

inline bool word_char(unsigned char c) {
    return sidebar_query::is_alnum(c) || c == '_';
}

// Case-insensitive find of a lowered needle.
inline std::size_t find_ci(std::string_view hay, std::string_view lowered,
                           std::size_t from = 0) {
    if (lowered.empty() || lowered.size() > hay.size() ||
        from > hay.size() - lowered.size())
        return std::string_view::npos;
    // The search runs over every title in the catalog a keystroke, so
    // most bytes should cost one compare: skip to the needle's first
    // byte (either case) with memchr's word-at-a-time scan where the
    // byte has no case, and a tight loop where it does.
    const unsigned char first = static_cast<unsigned char>(lowered[0]);
    const unsigned char other =
        first >= 'a' && first <= 'z'
            ? static_cast<unsigned char>(first - 'a' + 'A')
            : first;
    const std::size_t last = hay.size() - lowered.size();
    std::size_t i = from;
    while (i <= last) {
        if (first == other) {
            const void* at = std::memchr(hay.data() + i, first, last + 1 - i);
            if (at == nullptr) return std::string_view::npos;
            i = static_cast<std::size_t>(static_cast<const char*>(at) - hay.data());
        } else {
            while (i <= last) {
                const unsigned char c = static_cast<unsigned char>(hay[i]);
                if (c == first || c == other) break;
                ++i;
            }
            if (i > last) return std::string_view::npos;
        }
        bool ok = true;
        for (std::size_t j = 1; j < lowered.size() && ok; ++j) {
            unsigned char c = static_cast<unsigned char>(hay[i + j]);
            if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
            ok = c == static_cast<unsigned char>(lowered[j]);
        }
        if (ok) return i;
        ++i;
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
    const std::string& needle = q.lowered_text();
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
    const std::string& needle = q.lowered_text();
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
    // Resident lines only. A spilled doc leaves this empty and keeps the
    // count, because the feeder still has to know whether a held tail
    // reaches further than the digest did.
    std::vector<IndexLine> lines;
    std::size_t line_count = 0;
    bool spilled = false;
    bool tokens_truncated = false;
    std::vector<std::uint32_t> tokens;  // sorted id<<2 | word flags
    bool truncated = false;
    bool content = false;  // real message lines, not a preview alone
    bool has_link = false;
    bool has_diff = false;
    bool has_issue = false;
    bool has_code = false;
    bool has_status = false;
    std::size_t bytes = 0;
    std::size_t accounted_bytes = 0;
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
inline bool looks_like_issue(std::string_view s) {
    // No lowered copy: the index asks this about every line it admits,
    // and copying a preview to learn it names no issue was an
    // allocation a row.
    for (std::size_t at = find_ci(s, "iss-"); at != std::string_view::npos;
         at = find_ci(s, "iss-", at + 1)) {
        std::size_t j = at + 4;
        while (j < s.size()) {
            const unsigned char c = static_cast<unsigned char>(s[j]);
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9')))
                break;
            ++j;
        }
        if (j - at - 4 >= 4) return true;
    }
    return false;
}

class MessageIndex {
  public:
    explicit MessageIndex(std::size_t byte_budget = kMaxIndexBytes)
        : byte_budget_(byte_budget) {}

    // How a spilled conversation's lines come back. The feeder owns the
    // disk, so it owns this too; without one, spilled docs still match by
    // their postings and simply have no line to quote.
    void set_line_provider(
        std::function<std::vector<IndexLine>(const std::string&)> provider) {
        provider_ = std::move(provider);
    }
    [[nodiscard]] std::size_t vocabulary() const { return words_.size(); }
    // Visit a spilled doc's lines until the visitor stops, when the
    // feeder can stream them. Returns false when it can't, and tier()
    // then brings the lines back whole.
    void set_line_scanner(
        std::function<bool(const std::string&,
                           const std::function<bool(const IndexLine&)>&)> scanner) {
        scanner_ = std::move(scanner);
    }

    // Replace one session's lines. False when a ceiling refuses new
    // content; a preview already held stays held, and content already
    // indexed always updates, evicting the last-admitted conversations
    // if its growth needs the room.
    bool put(const std::string& id, std::vector<IndexLine> lines) {
        if (docs_.find(id) == docs_.end() && docs_.size() >= kMaxIndexedSessions) {
            ceiling_ = true;
            return false;
        }
        return put_prepared(prepare(id, std::move(lines)));
    }

    // One session's document, built without touching the index: retaining
    // the lines and tokenising them is nearly all of what indexing costs,
    // and it is the half a worker can do while the frame thread keeps
    // drawing. Admission -- the ceilings, the eviction, the version --
    // stays in put_prepared, on the thread that reads the index.
    struct Prepared {
        std::string id;
        IndexDoc doc;
        std::vector<std::pair<std::string, std::uint8_t>> tokens;
    };
    // `spilled` says the feeder can produce these lines again from disk,
    // so admission keeps the postings and drops the text.
    static Prepared prepare(const std::string& id, std::vector<IndexLine> lines,
                            bool spilled = false) {
        IndexDoc doc;
        doc.lines = retain(std::move(lines), doc.truncated);
        // Prose spends the token budget first, then status, then tools.
        std::vector<std::size_t> order(doc.lines.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            return rank(doc.lines[a].kind) < rank(doc.lines[b].kind);
        });
        std::vector<std::pair<std::string, std::uint8_t>> found;
        std::vector<std::pair<std::string, std::uint8_t>> tokens;
        std::unordered_map<std::string, std::size_t> seen;
        for (const std::size_t i : order) {
            const IndexLine& line = doc.lines[i];
            doc.bytes += line.text.size();
            if (line.kind != LineKind::Preview) doc.content = true;
            if (line.kind == LineKind::Status) doc.has_status = true;
            if (find_ci(line.text, "http://") != std::string_view::npos ||
                find_ci(line.text, "https://") != std::string_view::npos)
                doc.has_link = true;
            if (!doc.has_diff && looks_like_diff(line.text)) doc.has_diff = true;
            if (!doc.has_issue && looks_like_issue(line.text)) doc.has_issue = true;
            if (line.text.find('`') != std::string::npos) doc.has_code = true;
            found.clear();
            append_tokens_flagged(line.text, found);
            for (auto& [t, flags] : found) {
                // A preview holds a couple of dozen tokens and a hash
                // table built to dedupe it cost more than the scan it
                // saved, several thousand rows at a time. The table
                // appears only once a document is big enough to want one.
                if (seen.empty() && tokens.size() < 96) {
                    bool dup = false;
                    for (auto& held : tokens)
                        if (held.first == t) {
                            held.second |= flags;
                            dup = true;
                            break;
                        }
                    if (dup) continue;
                } else {
                    if (seen.empty())
                        for (std::size_t k = 0; k < tokens.size(); ++k)
                            seen.emplace(tokens[k].first, k);
                    if (const auto it = seen.find(t); it != seen.end()) {
                        tokens[it->second].second |= flags;
                        continue;
                    }
                }
                if (tokens.size() >= kMaxTokensPerSession) {
                    doc.truncated = true;
                    doc.tokens_truncated = true;
                    continue;
                }
                if (!seen.empty()) seen.emplace(t, tokens.size());
                tokens.emplace_back(std::move(t), flags);
            }
        }
        doc.line_count = doc.lines.size();
        doc.spilled = spilled;
        if (spilled) {
            doc.lines.clear();
            doc.lines.shrink_to_fit();
        }
        doc.accounted_bytes = accounted_of(id, doc, tokens.size());
        return Prepared{id, std::move(doc), std::move(tokens)};
    }

    bool put_prepared(Prepared prepared) {
        const std::string& id = prepared.id;
        IndexDoc& doc = prepared.doc;
        const auto existing = docs_.find(id);
        const bool known = existing != docs_.end();
        if (!known && docs_.size() >= kMaxIndexedSessions) {
            ceiling_ = true;
            return false;
        }
        // What this doc would add to the shared dictionary, counted
        // before anything is interned: a refused doc must not leave its
        // vocabulary behind, or the dictionary grows past the ceiling
        // one refusal at a time.
        std::size_t fresh_words = 0, fresh_bytes = 0;
        // The ids this walk found are the ids admission needs; asking
        // the dictionary twice a token, a preview a catalog row, was
        // a visible slice of a backend switch.
        std::vector<std::int64_t> word_ids;
        word_ids.reserve(prepared.tokens.size());
        for (const auto& [t, flags] : prepared.tokens) {
            const auto w = find_word(t);
            word_ids.push_back(w ? static_cast<std::int64_t>(*w) : -1);
            if (!w) { ++fresh_words; fresh_bytes += t.size(); }
        }
        const std::size_t dictionary_growth =
            fresh_words * 24 + fresh_bytes +
            (table_needs_growth(fresh_words) ? table_.size() * 4 : 0);
        if (doc.accounted_bytes + dictionary_growth > byte_budget_) {
            ceiling_ = true;
            return false;
        }
        const std::size_t old = known ? existing->second.accounted_bytes : 0;
        if (total_ - old + doc.accounted_bytes + dictionary_growth > byte_budget_) {
            ceiling_ = true;
            // First come keeps the room. The feeder's order is open,
            // recent, then the rest, so admitting a late digest by
            // evicting anything would trade away a conversation the
            // reader is likelier to search. Growth in content already
            // held is different: it stays current, and the conversations
            // admitted last give up the room.
            if (!(known && existing->second.content)) return false;
            while (total_ - old + doc.accounted_bytes + dictionary_growth > byte_budget_) {
                const auto victim = std::find_if(
                    order_.rbegin(), order_.rend(),
                    [&](const std::string& other) { return other != id; });
                if (victim == order_.rend()) return false;
                const std::string evicted = *victim;
                erase_doc(evicted);
            }
        }
        const bool was_content = known && existing->second.content;
        total_ = total_ - old + doc.accounted_bytes + dictionary_growth;
        doc.tokens.reserve(prepared.tokens.size());
        for (std::size_t i = 0; i < prepared.tokens.size(); ++i) {
            const auto& [t, flags] = prepared.tokens[i];
            const std::uint32_t w = word_ids[i] >= 0
                                        ? static_cast<std::uint32_t>(word_ids[i])
                                        : intern(t);
            doc.tokens.push_back((w << 2) | flags);
        }
        std::sort(doc.tokens.begin(), doc.tokens.end());
        line_cache_.erase(id);
        const bool content_now = doc.content;
        if (known)
            existing->second = std::move(doc);
        else
            docs_.emplace(id, std::move(doc));
        // Content admission is the order eviction reads, so a preview
        // upgraded now goes to the back rather than keeping the place
        // its catalog row took at sync time.
        if (!known)
            order_.push_back(id);
        else if (!was_content && content_now) {
            order_.erase(std::remove(order_.begin(), order_.end(), id),
                         order_.end());
            order_.push_back(id);
        }
        ++version_;
        return true;
    }

    [[nodiscard]] std::size_t byte_budget() const { return byte_budget_; }
    // A feeder about to admit a catalog of previews says so, rather
    // than rehashing its way there a row at a time.
    void reserve(std::size_t docs) {
        if (docs > docs_.size()) {
            docs_.reserve(docs);
            order_.reserve(docs);
        }
    }

    // A new ceiling, applied to the index the reader already has.
    // Growing only raises the bound and clears the full flag; the
    // feeder is what brings conversations back. Shrinking keeps the
    // longest prefix of the admission order that fits, because that
    // order is open and recent first and the conversations admitted
    // last are the ones a smaller index should lose.
    //
    // The dictionary has to shrink with it. Words are normally never
    // removed, since an evicted doc's words are usually another doc's
    // too, but at a smaller ceiling that kindness would defeat the
    // choice: the accounted bytes could stay over the bound with no
    // documents left, or keep a vocabulary nobody can search. So the
    // prefix is priced with the dictionary its own words need, and
    // compaction rebuilds the arena and table from those words alone.
    void set_byte_budget(std::size_t bytes) {
        if (bytes == byte_budget_) return;
        const bool growing = bytes > byte_budget_;
        byte_budget_ = bytes;
        ++version_;
        if (total_ <= bytes) {
            if (growing) ceiling_ = false;
            return;
        }
        std::vector<char> used(words_.size(), 0);
        std::size_t docBytes = 0, wordCount = 0, arenaBytes = 0, keep = 0;
        for (const std::string& id : order_) {
            const auto at = docs_.find(id);
            if (at == docs_.end()) break;
            const IndexDoc& doc = at->second;
            std::size_t fresh = 0, freshBytes = 0;
            for (const std::uint32_t token : doc.tokens)
                if (!used[token >> 2]) {
                    ++fresh;
                    freshBytes += words_[token >> 2].length;
                }
            if (docBytes + doc.accounted_bytes +
                    dictionary_accounted(wordCount + fresh,
                                         arenaBytes + freshBytes) >
                bytes)
                break;
            for (const std::uint32_t token : doc.tokens) used[token >> 2] = 1;
            docBytes += doc.accounted_bytes;
            wordCount += fresh;
            arenaBytes += freshBytes;
            ++keep;
        }
        const bool evicted = keep < order_.size();
        for (std::size_t i = keep; i < order_.size(); ++i) {
            docs_.erase(order_[i]);
            line_cache_.erase(order_[i]);
        }
        order_.resize(keep);
        line_order_.erase(
            std::remove_if(line_order_.begin(), line_order_.end(),
                           [&](const std::string& id) {
                               return docs_.find(id) == docs_.end();
                           }),
            line_order_.end());
        compact_dictionary(used);
        total_ = docBytes + dictionary_accounted(words_.size(), arena_.size());
        ceiling_ = evicted;
    }

    void erase(const std::string& id) {
        if (erase_doc(id)) ++version_;
    }
    [[nodiscard]] std::uint64_t version() const { return version_; }
    [[nodiscard]] const IndexDoc* doc(std::string_view id) const {
        const auto it = docs_.find(id);
        return it == docs_.end() ? nullptr : &it->second;
    }
    [[nodiscard]] std::size_t size() const { return docs_.size(); }
    [[nodiscard]] bool at_ceiling() const { return ceiling_; }
    [[nodiscard]] std::size_t accounted_bytes() const { return total_; }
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
    [[nodiscard]] bool matches(std::string_view id,
                               const sidebar_query::Query& q) const {
        if (q.terms.empty()) return false;
        const auto& plan = plan_for(q);
        if (plan.impossible) return false;
        const IndexDoc* d = doc(id);
        if (d == nullptr) return false;
        for (const auto& term : plan.terms) {
            if (term.exact && holds(d->tokens, *term.exact)) continue;
            if (!term.prefix_allowed) return false;
            bool any = false;
            for (const std::uint32_t token : d->tokens)
                if ((token >> 2) < prefix_marks_.size() &&
                    prefix_marks_[token >> 2] == plan.prefix_generation) {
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
            // The postings already know whether the phrase's words are
            // here at all. A title-only hit shouldn't pay for its digest,
            // unless truncation dropped words the lines still carry.
            const std::string& needle = q.lowered_text();
            const bool one_word =
                !needle.empty() &&
                std::all_of(needle.begin(), needle.end(), [](unsigned char c) {
                    return sidebar_query::is_alnum(c);
                });
            if (d->spilled && !d->tokens_truncated && d->content && one_word) {
                // The postings answer a one-word phrase whole: a token at
                // a word start that the needle opens, ending cleanly when
                // the reader finished the word.
                tier_ids(needle);
                const auto& ids = tier_ids_;
                // Walk whichever side is smaller: a broad needle opens
                // half the dictionary, and a binary search per word
                // against every hit was the ranking's whole bill.
                const auto answers = [&](std::uint32_t token) {
                    if (!(token & 1)) return false;
                    return q.last_term_prefix ||
                           (word_text(token >> 2) == needle && (token & 2));
                };
                if (ids.size() <= 16) {
                    for (const std::uint32_t w : ids) {
                        const auto it = std::lower_bound(
                            d->tokens.begin(), d->tokens.end(), w << 2);
                        if (it != d->tokens.end() && (*it >> 2) == w &&
                            answers(*it))
                            return 1;
                    }
                } else {
                    for (const std::uint32_t token : d->tokens)
                        if ((token >> 2) < tier_marks_.size() &&
                            tier_marks_[token >> 2] == tier_generation_ &&
                            answers(token))
                            return 1;
                }
            } else if (d->spilled && !d->tokens_truncated && !q.terms.empty() &&
                !matches(id, q)) {
                // fall through to the title tiers
            } else if (d->spilled && scanner_) {
                bool found = false;
                const bool handled = scanner_(id, [&](const IndexLine& line) {
                    found = line.kind != LineKind::Preview && has_phrase(line.text, q);
                    return !found;
                });
                if (handled) {
                    if (found) return 1;
                } else {
                    for (const IndexLine& line : lines_for(id, *d))
                        if (line.kind != LineKind::Preview && has_phrase(line.text, q))
                            return 1;
                }
            } else {
                for (const IndexLine& line : lines_for(id, *d))
                    if (line.kind != LineKind::Preview && has_phrase(line.text, q))
                        return 1;
            }
        }
        if (find_word_start(title, q.lowered_text()) !=
            std::string_view::npos)
            return 2;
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
            q.terms.empty() ? q.lowered_text() : q.terms.front();
        int matching = 0;
        const IndexLine* best = nullptr;
        int best_score = 99;
        std::size_t best_at = 0;
        const std::vector<IndexLine>& held = lines_for(id, *d);
        for (const IndexLine& line : held) {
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
                best_at = whole ? find_ci(line.text, q.lowered_text())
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
        const std::vector<IndexLine>& held = lines_for(id, *d);
        for (auto it = held.rbegin(); it != held.rend() && out.size() < cap;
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
    static int rank(LineKind k) {
        return k == LineKind::Tool ? 2
               : (k == LineKind::You || k == LineKind::Agent) ? 0
                                                               : 1;
    }

    // What one session may keep. A line is cut before lines are chosen,
    // so one enormous tool result cannot spend the whole allowance, and
    // prose is chosen before tool output with the newest first inside
    // each kind. The lines that survive keep their original order, which
    // is what snippets read as oldest-first.
    static std::vector<IndexLine> retain(std::vector<IndexLine> lines,
                                         bool& truncated) {
        std::size_t total = 0;
        for (IndexLine& line : lines) {
            const std::size_t cap = line.kind == LineKind::Preview
                                        ? kMaxPreviewBytes
                                        : kMaxLineBytes;
            if (line.text.size() > cap) {
                truncated = true;
                line.text.resize(cap);
                while (!line.text.empty() &&
                       (static_cast<unsigned char>(line.text.back()) & 0xC0) ==
                           0x80)
                    line.text.pop_back();
                if (!line.text.empty() &&
                    static_cast<unsigned char>(line.text.back()) >= 0xC0)
                    line.text.pop_back();
            }
            total += line.text.size();
        }
        if (total <= kMaxLineBytesPerSession) return lines;
        truncated = true;
        std::vector<bool> keep(lines.size(), false);
        std::size_t room = kMaxLineBytesPerSession;
        for (int wanted = 0; wanted <= 2; ++wanted)
            for (std::size_t i = lines.size(); i-- > 0;)
                if (rank(lines[i].kind) == wanted &&
                    lines[i].text.size() <= room) {
                    keep[i] = true;
                    room -= lines[i].text.size();
                }
        std::vector<IndexLine> out;
        for (std::size_t i = 0; i < lines.size(); ++i)
            if (keep[i]) out.push_back(std::move(lines[i]));
        return out;
    }

    // A deliberately ungenerous charge for what a doc holds. A spilled
    // doc's text isn't in it -- that's the point -- but its postings are,
    // and the map node, the admission-order entry and the id are charged
    // whether or not the lines stayed. The dictionary charges itself at
    // admission, when a doc actually grows it.
    static std::size_t accounted_of(const std::string& id,
                                    const IndexDoc& doc,
                                    std::size_t tokens) {
        std::size_t n = 512 + id.size() * 2 + tokens * sizeof(std::uint32_t);
        for (const IndexLine& line : doc.lines)
            n += 128 + line.text.size() + line.row_id.size();
        return n;
    }

    // The table an incrementally grown dictionary of this many words
    // ends with, and what the whole dictionary is charged at that size.
    static std::size_t table_size_for(std::size_t words) {
        if (words == 0) return 0;
        std::size_t size = 1024;
        while (words * 10 >= size * 7) size *= 2;
        return size;
    }
    static std::size_t dictionary_accounted(std::size_t words,
                                            std::size_t arenaBytes) {
        return words * 24 + arenaBytes + table_size_for(words) * sizeof(std::uint32_t);
    }

    // ---- The token dictionary -------------------------------------------
    //
    // One arena of word bytes, an offset and length a word, and an open
    // addressing table of ids. A hash set of strings a conversation paid
    // for "the" thousands of times and for a node and a bucket share every
    // time; this pays about twenty bytes a distinct word for the life of
    // the index. Words are never removed, because an evicted doc's words
    // are usually another doc's too and the arena is the small part.
    struct Word { std::uint32_t offset = 0, length = 0; };
    static std::uint64_t word_hash(std::string_view s) {
        std::uint64_t h = 1469598103934665603ull;
        for (const unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
        return h;
    }
    [[nodiscard]] std::string_view word_text(std::uint32_t id) const {
        const Word w = words_[id];
        return std::string_view(arena_).substr(w.offset, w.length);
    }
    [[nodiscard]] std::optional<std::uint32_t> find_word(std::string_view s) const {
        if (table_.empty()) return std::nullopt;
        std::size_t at = word_hash(s) & (table_.size() - 1);
        while (table_[at] != 0) {
            if (word_text(table_[at] - 1) == s) return table_[at] - 1;
            at = (at + 1) & (table_.size() - 1);
        }
        return std::nullopt;
    }
    [[nodiscard]] bool table_needs_growth(std::size_t fresh) const {
        return table_.empty() || (words_.size() + fresh) * 10 >= table_.size() * 7;
    }
    std::uint32_t intern(const std::string& s) {
        if (const auto found = find_word(s)) return *found;
        if (table_needs_growth(1)) {
            std::vector<std::uint32_t> next(table_.empty() ? 1024 : table_.size() * 2, 0);
            for (std::uint32_t id = 0; id < words_.size(); ++id) {
                std::size_t at = word_hash(word_text(id)) & (next.size() - 1);
                while (next[at] != 0) at = (at + 1) & (next.size() - 1);
                next[at] = id + 1;
            }
            table_ = std::move(next);
        }
        const auto id = static_cast<std::uint32_t>(words_.size());
        words_.push_back({static_cast<std::uint32_t>(arena_.size()),
                          static_cast<std::uint32_t>(s.size())});
        arena_ += s;
        std::size_t at = word_hash(s) & (table_.size() - 1);
        while (table_[at] != 0) at = (at + 1) & (table_.size() - 1);
        table_[at] = id + 1;
        return id;
    }

    // One query, resolved against the dictionary once. The carve asks
    // matches() about every row the title didn't admit, and resolving
    // the same terms -- the exact word, the prefix cache's hash lookup,
    // then a binary search for every word the prefix opened -- for
    // every one of those rows was most of a search keystroke. The plan
    // holds dictionary ids sorted by id, which is also the order a
    // document's postings keep, so a broad prefix is one merge over
    // the smaller side instead of hundreds of binary searches. It is
    // keyed by everything it read: the terms, the prefix rule, and
    // the index version, which every admission and compaction moves.
    struct PlannedTerm {
        std::optional<std::uint32_t> exact;
        std::vector<std::uint32_t> prefix;  // by id, longer than the term
        bool prefix_allowed = false;
    };
    struct QueryPlan {
        std::uint64_t version = 0;
        std::vector<std::string> terms_for;
        bool last_prefix = false;
        bool impossible = false;
        bool valid = false;
        std::uint32_t prefix_generation = 0;
        std::vector<PlannedTerm> terms;
    };
    const QueryPlan& plan_for(const sidebar_query::Query& q) const {
        if (plan_.valid && plan_.version == version_ &&
            plan_.last_prefix == q.last_term_prefix &&
            plan_.terms_for == q.terms)
            return plan_;
        plan_ = QueryPlan{};
        plan_.valid = true;
        plan_.version = version_;
        plan_.terms_for = q.terms;
        plan_.last_prefix = q.last_term_prefix;
        for (std::size_t i = 0; i < q.terms.size(); ++i) {
            PlannedTerm t;
            t.exact = find_word(q.terms[i]);
            t.prefix_allowed =
                i + 1 == q.terms.size() && q.last_term_prefix;
            if (t.prefix_allowed) {
                for (const std::uint32_t w : prefix_words(q.terms[i]))
                    if (word_text(w).size() > q.terms[i].size())
                        t.prefix.push_back(w);
                std::sort(t.prefix.begin(), t.prefix.end());
            }
            if (!t.exact && t.prefix.empty()) plan_.impossible = true;
            if (!t.prefix.empty()) {
                // Stamped beside the dictionary, so a document asks
                // about its own postings in one compare each. A merge
                // walked the prefix's id list a document, and a binary
                // search a posting wasn't much kinder.
                prefix_marks_.assign(words_.size(), 0);
                plan_.prefix_generation = ++mark_generation_;
                if (plan_.prefix_generation == 0)
                    plan_.prefix_generation = ++mark_generation_;
                for (const std::uint32_t w : t.prefix)
                    prefix_marks_[w] = plan_.prefix_generation;
            }
            plan_.terms.push_back(std::move(t));
        }
        return plan_;
    }
    const std::vector<std::uint32_t>& tier_ids(
        const std::string& needle) const {
        if (tier_version_ != version_ || tier_for_ != needle) {
            tier_version_ = version_;
            tier_for_ = needle;
            tier_ids_ = prefix_words(needle);
            std::sort(tier_ids_.begin(), tier_ids_.end());
            tier_marks_.assign(words_.size(), 0);
            tier_generation_ = ++mark_generation_;
            if (tier_generation_ == 0) tier_generation_ = ++mark_generation_;
            for (const std::uint32_t w : tier_ids_)
                tier_marks_[w] = tier_generation_;
        }
        return tier_ids_;
    }
    static bool holds(const std::vector<std::uint32_t>& tokens,
                      std::uint32_t word) {
        const auto it =
            std::lower_bound(tokens.begin(), tokens.end(), word << 2);
        return it != tokens.end() && (*it >> 2) == word;
    }

    // Dictionary ids a prefix opens, from a sorted view of the
    // vocabulary. Scanning a conversation's postings for a prefix was
    // fine when the ceiling admitted a third of the catalog; at full
    // coverage it's millions of word comparisons a keystroke.
    const std::vector<std::uint32_t>& prefix_words(const std::string& prefix) const {
        if (sorted_words_.size() != words_.size()) {
            // Only the new words sort; the rest merges. A transcript
            // landing used to make the next keystroke re-sort the
            // whole dictionary to learn where its few new words sit.
            const std::size_t held = sorted_words_.size();
            if (held > words_.size()) sorted_words_.clear();
            const std::size_t base = sorted_words_.size();
            for (std::uint32_t i = static_cast<std::uint32_t>(base);
                 i < words_.size(); ++i)
                sorted_words_.push_back(i);
            const auto before = [&](std::uint32_t a, std::uint32_t b) {
                return word_text(a) < word_text(b);
            };
            std::sort(sorted_words_.begin() + static_cast<long>(base),
                      sorted_words_.end(), before);
            std::inplace_merge(sorted_words_.begin(),
                               sorted_words_.begin() + static_cast<long>(base),
                               sorted_words_.end(), before);
            prefix_cache_.clear();
        }
        if (const auto it = prefix_cache_.find(prefix); it != prefix_cache_.end())
            return it->second;
        std::vector<std::uint32_t> out;
        auto at = std::lower_bound(
            sorted_words_.begin(), sorted_words_.end(), prefix,
            [&](std::uint32_t id, const std::string& value) { return word_text(id) < value; });
        for (; at != sorted_words_.end(); ++at) {
            const std::string_view word = word_text(*at);
            if (word.size() < prefix.size() || word.compare(0, prefix.size(), prefix) != 0) break;
            out.push_back(*at);
        }
        if (prefix_cache_.size() >= 64) prefix_cache_.clear();
        return prefix_cache_.emplace(prefix, std::move(out)).first->second;
    }

    // A doc's lines, resident or brought back. The cache holds a few
    // conversations because ranking and then quoting the same hit
    // shouldn't read its digest twice, and it's small because a broad
    // query touches thousands of hits exactly once.
    const std::vector<IndexLine>& lines_for(const std::string& id,
                                            const IndexDoc& doc) const {
        if (!doc.spilled) return doc.lines;
        if (const auto it = line_cache_.find(id); it != line_cache_.end()) {
            line_order_.erase(std::remove(line_order_.begin(), line_order_.end(), id),
                              line_order_.end());
            line_order_.push_back(id);
            return it->second;
        }
        std::vector<IndexLine> lines;
        if (provider_) {
            bool truncated = false;
            lines = retain(provider_(id), truncated);
        }
        while (line_cache_.size() >= 8 && !line_order_.empty()) {
            line_cache_.erase(line_order_.front());
            line_order_.erase(line_order_.begin());
        }
        line_order_.push_back(id);
        return line_cache_.emplace(id, std::move(lines)).first->second;
    }

    // Rebuild the arena, words and table from the words the kept docs
    // still use, remapping every posting. The prefix view is derived,
    // so it goes rather than being remapped too.
    void compact_dictionary(const std::vector<char>& used) {
        std::vector<std::uint32_t> remap(words_.size(), 0);
        std::string arena;
        std::vector<Word> words;
        for (std::size_t old = 0; old < words_.size(); ++old) {
            if (!used[old]) continue;
            remap[old] = static_cast<std::uint32_t>(words.size());
            const std::string_view text = word_text(static_cast<std::uint32_t>(old));
            words.push_back({static_cast<std::uint32_t>(arena.size()),
                             static_cast<std::uint32_t>(text.size())});
            arena += text;
        }
        words_ = std::move(words);
        arena_ = std::move(arena);
        words_.shrink_to_fit();
        arena_.shrink_to_fit();
        table_.assign(table_size_for(words_.size()), 0);
        for (std::uint32_t id = 0; id < words_.size(); ++id) {
            std::size_t at = word_hash(word_text(id)) & (table_.size() - 1);
            while (table_[at] != 0) at = (at + 1) & (table_.size() - 1);
            table_[at] = id + 1;
        }
        for (auto& [id, doc] : docs_) {
            (void)id;
            for (std::uint32_t& token : doc.tokens)
                token = (remap[token >> 2] << 2) | (token & 3);
            std::sort(doc.tokens.begin(), doc.tokens.end());
        }
        sorted_words_.clear();
        sorted_words_.shrink_to_fit();
        prefix_cache_.clear();
    }

    bool erase_doc(const std::string& id) {
        const auto it = docs_.find(id);
        if (it == docs_.end()) return false;
        total_ -= it->second.accounted_bytes;
        docs_.erase(it);
        line_cache_.erase(id);
        line_order_.erase(std::remove(line_order_.begin(), line_order_.end(), id),
                          line_order_.end());
        order_.erase(std::remove(order_.begin(), order_.end(), id),
                     order_.end());
        return true;
    }

    struct TextHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view v) const {
            return std::hash<std::string_view>{}(v);
        }
    };
    std::unordered_map<std::string, IndexDoc, TextHash, std::equal_to<>> docs_;
    std::string arena_;
    std::vector<Word> words_;
    std::vector<std::uint32_t> table_;  // id + 1, power of two
    std::function<std::vector<IndexLine>(const std::string&)> provider_;
    std::function<bool(const std::string&,
                       const std::function<bool(const IndexLine&)>&)> scanner_;
    mutable std::unordered_map<std::string, std::vector<IndexLine>> line_cache_;
    mutable std::vector<std::string> line_order_;
    mutable std::vector<std::uint32_t> sorted_words_;
    mutable std::unordered_map<std::string, std::vector<std::uint32_t>> prefix_cache_;
    mutable QueryPlan plan_;
    mutable std::vector<std::uint32_t> tier_ids_;
    mutable std::string tier_for_;
    mutable std::uint64_t tier_version_ = 0;
    mutable std::vector<std::uint32_t> prefix_marks_;
    mutable std::vector<std::uint32_t> tier_marks_;
    mutable std::uint32_t mark_generation_ = 0;
    mutable std::uint32_t tier_generation_ = 0;
    std::vector<std::string> order_;  // admission order, content last
    std::size_t byte_budget_;
    std::size_t total_ = 0;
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
