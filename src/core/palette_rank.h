#pragma once

// ---------------------------------------------------------------------------
// The command palette's rows and ranking, pure.
//
// The score is the reference's: a subsequence fuzzy match over the title,
// with keywords and detail counting only when they contain the whole typed
// query, at 55%. Ten a matched character, +30 at title start, +20 at a
// word start, a streak bonus capped at four, -1 an internal gap, +45 for
// the whole query at a word start or +15 inside a word, minus the title's
// length over ten. Edge bracket tags of up to five characters drop and
// dashes fold to spaces, because "[P] fix-the-thing" should answer to
// "fix the".
//
// Kind bias puts commands ahead of tabs ahead of settings, views and
// Spaces ahead of threads, and equal scores keep source order. The empty
// palette is not eight commands: nothing caps the local list, nine rows
// are visible and the rest scroll, and threads are in it from the first
// frame. A typed query runs exact Spaces, sessions the query strongly
// names, prefix Spaces, Start session, then the remaining ranked rows,
// so a loose subsequence hit never outranks starting the thing you typed.
//
// The corpus is prepared once for the revisions it came from: a Candidate
// carries its row beside the folded title, keywords and detail, so a new
// query only scores those fields. Ranking never mutates a candidate, and
// Corpus below is the small cache that says when preparing happens again.
// The score itself hasn't changed; test_palette_ranking.cpp keeps the
// pre-cache ranking as an oracle and compares whole rows, scores included.
//
// Scoped prefixes from the preview -- term:, chat:, file:, site: -- narrow
// to one kind and drop the synthetic Start session row. This client has
// no terminals, touched files, past chats or browser panes yet, so those
// corpora are empty here rather than faked; chat: still keeps the threads
// and tabs the preview says it keeps, and a bare prefix lists its kind. A
// leading > is the command habit instead: actions only, with no threads,
// settings or synthetic rows, and no scoped-prefix cap, because the action
// list is longer than sixty by design.
//
// Submenus are pages in the same corpus. A row names the page it sits on
// and, when it is a parent, the page it opens; page ids nest with slashes,
// so an empty query lists exactly one page while a typed query searches
// that page's whole subtree. That is what lets a leaf two menus deep answer
// to its name from the top without a second index built for the purpose.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::palette {

enum class Kind {
    NewSession, Tab, Thread, Child, Command, Settings, View, Space,
    Issue, Chat, Link, Terminal, File, PastChat, Site,
};

inline std::string_view kind_caption(Kind k) {
    switch (k) {
        case Kind::NewSession: return "New session";
        case Kind::Tab: return "Open tab";
        case Kind::Thread: return "Thread";
        case Kind::Child: return "Sub-agent";
        case Kind::Command: return "Command";
        case Kind::Settings: return "Settings";
        case Kind::View: return "Smart view";
        case Kind::Space: return "Go to Space";
        case Kind::Issue: return "Issue";
        case Kind::Chat: return "Chats";
        case Kind::Link: return "Open link";
        case Kind::Terminal: return "Terminal";
        case Kind::File: return "File";
        case Kind::PastChat: return "Past chat";
        case Kind::Site: return "Site";
    }
    return "";
}

inline double kind_bias(Kind k) {
    switch (k) {
        case Kind::Command: return 20;
        case Kind::Tab: return 15;
        case Kind::Settings:
        case Kind::View:
        case Kind::Space: return 5;
        case Kind::Child: return -10;
        default: return 0;
    }
}

struct Row {
    Kind kind = Kind::Thread;
    std::string id;       // stable identity; selection follows this
    std::string title;
    std::string detail;
    std::string keywords;
    std::string chord;
    int source = 0;       // source order across every corpus
    double score = 0;
    std::string page;     // the submenu page this row sits on; "" is the top
    std::string opens;    // the page a parent row opens; "" is a leaf
    // The pages above the one a parent opens, id and title a page,
    // because a parent found by typing at the top still has to land
    // with its whole trail behind it. Only parents carry one.
    std::vector<std::pair<std::string, std::string>> trail;
    bool destructive = false;
};

inline std::string folded(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == '-' || c == '_') ch = ' ';
        else if (c >= 'A' && c <= 'Z')
            ch = static_cast<char>(c - 'A' + 'a');
    }
    // Edge bracket tags of up to five characters: "[P] thing", "thing [x]".
    if (out.size() > 2 && out[0] == '[') {
        const std::size_t close = out.find(']');
        if (close != std::string::npos && close <= 6) {
            std::size_t at = close + 1;
            while (at < out.size() && out[at] == ' ') ++at;
            out.erase(0, at);
        }
    }
    if (out.size() > 2 && out.back() == ']') {
        const std::size_t open = out.rfind('[');
        if (open != std::string::npos && out.size() - open <= 7) {
            std::size_t end = open;
            while (end > 0 && out[end - 1] == ' ') --end;
            out.resize(end);
        }
    }
    return out;
}

inline bool word_start(std::string_view s, std::size_t i) {
    return i == 0 || s[i - 1] == ' ' || s[i - 1] == '/' || s[i - 1] == '.';
}

// One subsequence match, scored, or nothing. The walk is greedy from the
// best first hit it can find -- a word start beats an earlier mid-word
// letter, which is what makes initials work. Both inputs arrive folded:
// the query once a ranking, the field once when its candidate was made.
inline std::optional<double> fuzzy_score_folded(std::string_view title,
                                                std::string_view query) {
    if (query.empty()) return 0.0;
    if (title.empty()) return std::nullopt;
    // Two walks, best valid one wins. The word-start walk makes initials
    // land where a reader meant them, but on its own it can walk a letter
    // past the only letters that could have finished the query --
    // "decision before" against "needs a decision before it" is exactly
    // that. The earliest walk always finishes a real subsequence. A walk
    // scores its hits as it finds them rather than collecting them in a
    // vector a candidate a query; every term before the length penalty is
    // an integer, so the double it builds is the one the collection built.
    // The whole-query bonus doesn't depend on the walk, so it isn't
    // searched for twice.
    double wholeBonus = 0;
    if (const std::size_t whole = title.find(query);
        whole != std::string_view::npos)
        wholeBonus = word_start(title, whole) ? 45 : 15;
    bool skipped = false;
    const auto walk = [&](bool prefer_word_starts) -> std::optional<double> {
        std::size_t at = 0, hits = 0, first = 0, previous = 0;
        double score = 0;
        int streak = 0;
        for (const char c : query) {
            if (c == ' ') continue;
            std::size_t found = std::string_view::npos;
            for (std::size_t i = at; i < title.size(); ++i)
                if (title[i] == c) {
                    if (found == std::string_view::npos) found = i;
                    if (!prefer_word_starts) break;
                    if (word_start(title, i)) {
                        if (i != found) skipped = true;
                        found = i;
                        break;
                    }
                    if (i > found + 12) break;
                }
            if (found == std::string_view::npos) return std::nullopt;
            if (hits == 0) first = found;
            if (word_start(title, found)) score += 20;
            if (hits > 0) {
                if (found == previous + 1) {
                    ++streak;
                    score += 5.0 * std::min(streak, 4);
                } else {
                    streak = 0;
                    score -= static_cast<double>(found - previous - 1);
                }
            }
            previous = found;
            ++hits;
            at = found + 1;
        }
        if (hits == 0) return std::nullopt;  // a query of spaces matches nothing
        score += 10.0 * static_cast<double>(hits);
        if (first == 0) score += 30;
        score += wholeBonus;
        score -= static_cast<double>(title.size()) / 10.0;
        return score;
    };
    // When the word-start walk never passed an earlier letter, the
    // earliest walk is the same walk; most candidates a broad query
    // admits are exactly that case.
    std::optional<double> best = walk(true);
    if (skipped || !best) {
        const auto score = walk(false);
        if (score && (!best || *score > *best)) best = score;
    }
    return best;
}

inline std::optional<double> fuzzy_score(std::string_view title_raw,
                                         std::string_view query_raw) {
    return fuzzy_score_folded(folded(title_raw), folded(query_raw));
}

// A row ready to be scored against any number of queries. `typed_only` is
// for the one command the empty palette leaves out because its synthetic
// New conversation row already says it; the corpus holds the command
// either way, and ranking decides by the query in front of it.
// Which bytes a field holds, as two words. A fuzzy match needs every
// query byte somewhere in the title, and a keywords or detail match
// needs the whole query inside it, so a candidate missing one byte
// can't score however the walks would have gone. Most of a catalog is
// that candidate on most keystrokes, and two ANDs say so where two
// walks over the title used to.
using ByteMask = std::array<std::uint64_t, 2>;
inline ByteMask byte_mask(std::string_view text) {
    ByteMask mask{0, 0};
    for (const unsigned char c : text)
        if (c != ' ' && c < 128) mask[c >> 6] |= 1ULL << (c & 63);
    return mask;
}
inline bool mask_covers(const ByteMask& field, const ByteMask& query) {
    return (field[0] & query[0]) == query[0] &&
           (field[1] & query[1]) == query[1];
}

struct Candidate {
    Row row;
    std::string folded_title;
    std::string folded_keywords;
    std::string folded_detail;
    ByteMask title_mask{0, 0};
    ByteMask keywords_mask{0, 0};
    ByteMask detail_mask{0, 0};
    bool typed_only = false;
};
inline Candidate prepare(Row row, bool typed_only = false) {
    Candidate c;
    c.folded_title = folded(row.title);
    c.folded_keywords = folded(row.keywords);
    c.folded_detail = folded(row.detail);
    c.title_mask = byte_mask(c.folded_title);
    c.keywords_mask = byte_mask(c.folded_keywords);
    c.detail_mask = byte_mask(c.folded_detail);
    c.row = std::move(row);
    c.typed_only = typed_only;
    return c;
}
inline std::vector<Candidate> prepare(std::vector<Row> rows) {
    std::vector<Candidate> out;
    out.reserve(rows.size());
    for (Row& row : rows) out.push_back(prepare(std::move(row)));
    return out;
}

// The candidates for one set of revisions, rebuilt only when the caller's
// key moves. The key is the caller's because only it knows what its rows
// read -- catalogs, tabs, views, enabled commands -- and this cache doesn't
// get to guess a subset of that and go stale on the rest.
template <typename Key>
class Corpus {
   public:
    template <typename Build>
    const std::vector<Candidate>& get(const Key& key, Build&& build) {
        if (!key_ || !(*key_ == key)) {
            candidates_ = build();
            key_ = key;
            ++rebuilds_;
        }
        return candidates_;
    }
    void clear() {
        candidates_.clear();
        candidates_.shrink_to_fit();
        key_.reset();
    }
    [[nodiscard]] bool empty() const { return candidates_.empty(); }
    [[nodiscard]] std::size_t rebuilds() const { return rebuilds_; }

   private:
    std::optional<Key> key_;
    std::vector<Candidate> candidates_;
    std::size_t rebuilds_ = 0;
};

inline std::optional<double> candidate_score(
    const Candidate& c, std::string_view folded_query,
    const ByteMask& query_mask) {
    std::optional<double> best;
    if (mask_covers(c.title_mask, query_mask))
        best = fuzzy_score_folded(c.folded_title, folded_query);
    for (const auto& [extra, mask] :
         {std::pair{&c.folded_keywords, &c.keywords_mask},
          std::pair{&c.folded_detail, &c.detail_mask}}) {
        if (extra->empty() || !mask_covers(*mask, query_mask) ||
            std::string_view(*extra).find(folded_query) == std::string_view::npos)
            continue;
        const auto score = fuzzy_score_folded(*extra, folded_query);
        if (score) {
            const double weighted = *score * 0.55;
            if (!best || weighted > *best) best = weighted;
        }
    }
    if (!best) return std::nullopt;
    return *best + kind_bias(c.row.kind);
}

inline std::optional<double> row_score(const Row& row, std::string_view query) {
    const std::string q = folded(query);
    return candidate_score(prepare(row), q, byte_mask(q));
}

// A session the query strongly names: 3+ folded characters and a whole,
// prefix, or whole-at-word-start title match.
inline bool strongly_names_folded(std::string_view title, std::string_view query) {
    if (query.size() < 3) return false;
    if (title == query || title.rfind(query, 0) == 0) return true;
    for (std::size_t at = title.find(query); at != std::string_view::npos;
         at = title.find(query, at + 1))
        if (word_start(title, at)) return true;
    return false;
}
inline bool strongly_names(std::string_view title_raw, std::string_view query_raw) {
    return strongly_names_folded(folded(title_raw), folded(query_raw));
}

struct Scoped {
    std::string prefix;  // term|chat|file|site, "" for plain
    std::string query;
    bool actions_only = false;  // a leading >
};
inline Scoped scoped_query(std::string_view raw) {
    std::string_view head = raw;
    while (!head.empty() && (head.front() == ' ' || head.front() == '\t'))
        head.remove_prefix(1);
    if (!head.empty() && head.front() == '>')
        return {"", std::string(head.substr(1)), true};
    for (const std::string_view p : {"term:", "chat:", "file:", "site:"})
        if (raw.size() >= p.size() && folded(raw.substr(0, p.size())) == p) {
            std::string rest(raw.substr(p.size()));
            while (!rest.empty() && rest.front() == ' ') rest.erase(rest.begin());
            return {std::string(p.substr(0, p.size() - 1)), rest};
        }
    return {"", std::string(raw)};
}

inline bool in_scope(Kind k, const std::string& prefix) {
    if (prefix.empty()) return true;
    if (prefix == "term") return k == Kind::Terminal;
    if (prefix == "file") return k == Kind::File;
    if (prefix == "site") return k == Kind::Site;
    if (prefix == "chat")
        return k == Kind::Tab || k == Kind::Thread || k == Kind::Child ||
               k == Kind::Chat || k == Kind::PastChat;
    return true;
}

// The whole order, from every corpus in source order. `start` is the
// synthetic row (New conversation empty, Start session typed) or nothing
// for a scoped query; `link` is a typed diff/task row when there is one.
// The answer as references: the corpus owns the rows and outlives the
// query, and the synthetics are the caller's. Copying every surviving
// row -- strings and all -- was a keystroke's second catalog walk, and
// a broad query survives most of the catalog.
struct RankedRow {
    const Row* row;
    double score = 0;
};
inline std::vector<RankedRow> rank_prepared_refs(
    const std::vector<Candidate>& candidates, std::string_view raw,
    const Row* start, const Row* link = nullptr,
    std::string_view page = "") {
    const Scoped scoped = scoped_query(raw);
    const std::string query = [&] {
        std::string q = scoped.query;
        while (!q.empty() && q.front() == ' ') q.erase(q.begin());
        while (!q.empty() && q.back() == ' ') q.pop_back();
        return q;
    }();
    const bool typed =
        raw.find_first_not_of(" \t") != std::string_view::npos;
    const auto admits = [&](const Candidate& c) {
        // Empty lists one page; typed searches its subtree, which at the
        // top is everything. Page ids carry their parents, so the test
        // is a prefix rather than a walk over parents nobody stored.
        const bool here =
            query.empty()
                ? c.row.page == page
                : page.empty() || c.row.page == page ||
                      (c.row.page.size() > page.size() &&
                       c.row.page.compare(0, page.size(), page) == 0 &&
                       c.row.page[page.size()] == '/');
        return here && in_scope(c.row.kind, scoped.prefix) &&
               (!scoped.actions_only || c.row.kind == Kind::Command) &&
               (typed || !c.typed_only);
    };
    const auto by_score = [](double a_score, const Candidate* a,
                             double b_score, const Candidate* b) {
        if (a_score != b_score) return a_score > b_score;
        return a->row.source < b->row.source;
    };

    if (query.empty()) {
        // Empty excludes non-tab children. Bias still applies, so the
        // order runs New conversation, commands, tabs, then settings,
        // views and Spaces in source order, then threads. No local cap.
        std::vector<const Candidate*> kept;
        kept.reserve(candidates.size());
        for (const Candidate& c : candidates)
            if (admits(c) && c.row.kind != Kind::Child) kept.push_back(&c);
        std::stable_sort(kept.begin(), kept.end(),
                         [&](const Candidate* a, const Candidate* b) {
                             return by_score(kind_bias(a->row.kind), a,
                                             kind_bias(b->row.kind), b);
                         });
        if (!scoped.prefix.empty() && kept.size() > 60) kept.resize(60);
        std::vector<RankedRow> rows;
        rows.reserve(kept.size() + 1);
        if (scoped.prefix.empty() && !scoped.actions_only && page.empty() &&
            start != nullptr)
            rows.push_back({start, start->score});
        for (const Candidate* c : kept)
            rows.push_back({&c->row, kind_bias(c->row.kind)});
        return rows;
    }

    const std::string folded_query = folded(query);
    const ByteMask query_mask = byte_mask(folded_query);
    struct Matched {
        const Candidate* candidate;
        double score;
        int band = 3;
    };
    std::vector<Matched> matched;
    matched.reserve(candidates.size());
    for (const Candidate& c : candidates)
        if (admits(c))
            if (const auto score = candidate_score(c, folded_query, query_mask))
                matched.push_back({&c, *score});
    std::stable_sort(matched.begin(), matched.end(),
                     [&](const Matched& a, const Matched& b) {
                         return by_score(a.score, a.candidate, b.score,
                                         b.candidate);
                     });
    const auto copy = [](std::vector<RankedRow>& out, const Matched& m) {
        out.push_back({&m.candidate->row, m.score});
    };
    if (!scoped.prefix.empty() || scoped.actions_only || !page.empty()) {
        // The scoped prefixes keep their cap; actions and a submenu page
        // don't take it, because both are lists the reader asked for by
        // name and neither is sixty rows long by accident.
        if (!scoped.prefix.empty() && matched.size() > 60) matched.resize(60);
        std::vector<RankedRow> out;
        out.reserve(matched.size());
        for (const Matched& m : matched) copy(out, m);
        return out;
    }
    // Exact Spaces, then sessions the query strongly names, then prefix
    // Spaces. A row takes the first of those it earns, which is what the
    // old three removing passes did; each band keeps ranked order.
    const auto band = [&](const Candidate& c) {
        if (c.row.kind == Kind::Space && c.folded_title == folded_query)
            return 0;
        if ((c.row.kind == Kind::Thread || c.row.kind == Kind::Tab ||
             c.row.kind == Kind::Child) &&
            strongly_names_folded(c.folded_title, folded_query))
            return 1;
        if (c.row.kind == Kind::Space &&
            std::string_view(c.folded_title).rfind(folded_query, 0) == 0)
            return 2;
        return 3;
    };
    for (Matched& m : matched) m.band = band(*m.candidate);
    std::vector<RankedRow> out;
    out.reserve(matched.size() + 2);
    if (link != nullptr) out.push_back({link, link->score});
    for (int want = 0; want < 3; ++want)
        for (const Matched& m : matched)
            if (m.band == want) copy(out, m);
    if (start != nullptr) out.push_back({start, start->score});
    // Everything else ranked, each everything-kind capped at five on a
    // plain query of two or more characters.
    std::vector<std::pair<Kind, int>> counts;
    for (const Matched& m : matched) {
        if (m.band != 3) continue;
        const Row& r = m.candidate->row;
        if (r.kind == Kind::Terminal || r.kind == Kind::File ||
            r.kind == Kind::PastChat || r.kind == Kind::Site) {
            if (query.size() < 2) continue;
            int& n = [&]() -> int& {
                for (auto& [k, c] : counts)
                    if (k == r.kind) return c;
                counts.emplace_back(r.kind, 0);
                return counts.back().second;
            }();
            if (++n > 5) continue;
        }
        copy(out, m);
    }
    return out;
}

// Owned rows, for tests and the one-shot callers.
inline std::vector<Row> rank_prepared(const std::vector<Candidate>& candidates,
                                      std::string_view raw,
                                      std::optional<Row> start,
                                      std::optional<Row> link = std::nullopt,
                                      std::string_view page = "") {
    std::vector<Row> out;
    for (const RankedRow& r : rank_prepared_refs(
             candidates, raw, start ? &*start : nullptr,
             link ? &*link : nullptr, page)) {
        out.push_back(*r.row);
        out.back().score = r.score;
    }
    return out;
}

inline std::vector<Row> rank(std::vector<Row> rows, std::string_view raw,
                             std::optional<Row> start,
                             std::optional<Row> link = std::nullopt,
                             std::string_view page = "") {
    return rank_prepared(prepare(std::move(rows)), raw, std::move(start),
                         std::move(link), page);
}

// A whole typed diff or task number. The caller supplies the URL, because
// where internal links live is the app's knowledge, not the ranking's.
inline std::optional<std::pair<char, std::string>> typed_link(std::string_view raw) {
    std::string q;
    for (const char c : raw)
        if (c != ' ' && c != '\t') q.push_back(c);
    if (q.size() < 2) return std::nullopt;
    const char head = static_cast<char>(std::toupper(static_cast<unsigned char>(q[0])));
    if (head != 'D' && head != 'T') return std::nullopt;
    for (std::size_t i = 1; i < q.size(); ++i)
        if (q[i] < '0' || q[i] > '9') return std::nullopt;
    if (q.substr(1).find_first_not_of('0') == std::string::npos) return std::nullopt;
    return std::pair{head, q.substr(1)};
}

}  // namespace hanabi::palette
