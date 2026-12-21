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
// Scoped prefixes from the preview -- term:, chat:, file:, site: -- narrow
// to one kind and drop the synthetic Start session row. This client has
// no terminals, touched files, past chats or browser panes yet, so those
// corpora are empty here rather than faked; chat: still keeps the threads
// and tabs the preview says it keeps, and a bare prefix lists its kind.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cctype>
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
};

inline std::string folded(std::string_view s) {
    std::string out;
    for (const unsigned char c : s) {
        if (c == '-' || c == '_') out.push_back(' ');
        else out.push_back(c >= 'A' && c <= 'Z'
                               ? static_cast<char>(c - 'A' + 'a')
                               : static_cast<char>(c));
    }
    // Edge bracket tags of up to five characters: "[P] thing", "thing [x]".
    if (out.size() > 2 && out[0] == '[') {
        const std::size_t close = out.find(']');
        if (close != std::string::npos && close <= 6) {
            std::size_t at = close + 1;
            while (at < out.size() && out[at] == ' ') ++at;
            out = out.substr(at);
        }
    }
    if (out.size() > 2 && out.back() == ']') {
        const std::size_t open = out.rfind('[');
        if (open != std::string::npos && out.size() - open <= 7) {
            std::size_t end = open;
            while (end > 0 && out[end - 1] == ' ') --end;
            out = out.substr(0, end);
        }
    }
    return out;
}

inline bool word_start(const std::string& s, std::size_t i) {
    return i == 0 || s[i - 1] == ' ' || s[i - 1] == '/' || s[i - 1] == '.';
}

// One subsequence match, scored, or nothing. The walk is greedy from the
// best first hit it can find -- a word start beats an earlier mid-word
// letter, which is what makes initials work.
inline std::optional<double> fuzzy_score(std::string_view title_raw,
                                         std::string_view query_raw) {
    const std::string title = folded(title_raw);
    const std::string query = folded(query_raw);
    if (query.empty()) return 0.0;
    if (title.empty()) return std::nullopt;
    // Two walks, best valid one wins. The word-start walk makes initials
    // land where a reader meant them, but on its own it can walk a letter
    // past the only letters that could have finished the query --
    // "decision before" against "needs a decision before it" is exactly
    // that. The earliest walk always finishes a real subsequence.
    const auto walk = [&](bool prefer_word_starts) {
        std::vector<std::size_t> hits;
        std::size_t at = 0;
        for (const char c : query) {
            if (c == ' ') continue;
            std::size_t found = std::string::npos;
            for (std::size_t i = at; i < title.size(); ++i)
                if (title[i] == c) {
                    if (found == std::string::npos) found = i;
                    if (!prefer_word_starts) break;
                    if (word_start(title, i)) { found = i; break; }
                    if (i > found + 12) break;
                }
            if (found == std::string::npos) return std::vector<std::size_t>{};
            hits.push_back(found);
            at = found + 1;
        }
        return hits;
    };
    std::optional<double> best;
    for (const bool prefer : {true, false}) {
        const auto hits = walk(prefer);
        if (hits.empty()) continue;
        double score = 10.0 * static_cast<double>(hits.size());
        if (hits[0] == 0) score += 30;
        int streak = 0;
        for (std::size_t i = 0; i < hits.size(); ++i) {
            if (word_start(title, hits[i])) score += 20;
            if (i > 0) {
                if (hits[i] == hits[i - 1] + 1) {
                    ++streak;
                    score += 5.0 * std::min(streak, 4);
                } else {
                    streak = 0;
                    score -= static_cast<double>(hits[i] - hits[i - 1] - 1);
                }
            }
        }
        if (const std::size_t whole = title.find(query); whole != std::string::npos)
            score += word_start(title, whole) ? 45 : 15;
        score -= static_cast<double>(title.size()) / 10.0;
        if (!best || score > *best) best = score;
    }
    return best;
}

inline std::optional<double> row_score(const Row& row, std::string_view query) {
    std::optional<double> best = fuzzy_score(row.title, query);
    const std::string q = folded(query);
    for (const std::string* extra : {&row.keywords, &row.detail}) {
        if (extra->empty() || folded(*extra).find(q) == std::string::npos)
            continue;
        const auto score = fuzzy_score(*extra, query);
        if (score) {
            const double weighted = *score * 0.55;
            if (!best || weighted > *best) best = weighted;
        }
    }
    if (!best) return std::nullopt;
    return *best + kind_bias(row.kind);
}

// A session the query strongly names: 3+ folded characters and a whole,
// prefix, or whole-at-word-start title match.
inline bool strongly_names(std::string_view title_raw, std::string_view query_raw) {
    const std::string title = folded(title_raw);
    const std::string query = folded(query_raw);
    if (query.size() < 3) return false;
    if (title == query || title.rfind(query, 0) == 0) return true;
    for (std::size_t at = title.find(query); at != std::string::npos;
         at = title.find(query, at + 1))
        if (word_start(title, at)) return true;
    return false;
}

struct Scoped {
    std::string prefix;  // term|chat|file|site, "" for plain
    std::string query;
};
inline Scoped scoped_query(std::string_view raw) {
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
inline std::vector<Row> rank(std::vector<Row> rows, std::string_view raw,
                             std::optional<Row> start,
                             std::optional<Row> link = std::nullopt) {
    const Scoped scoped = scoped_query(raw);
    const std::string query = [&] {
        std::string q = scoped.query;
        while (!q.empty() && q.front() == ' ') q.erase(q.begin());
        while (!q.empty() && q.back() == ' ') q.pop_back();
        return q;
    }();
    std::erase_if(rows, [&](const Row& r) { return !in_scope(r.kind, scoped.prefix); });

    if (query.empty()) {
        // Empty excludes non-tab children. Bias still applies, so the
        // order runs New conversation, commands, tabs, then settings,
        // views and Spaces in source order, then threads. No local cap.
        std::erase_if(rows, [](const Row& r) { return r.kind == Kind::Child; });
        for (Row& r : rows) r.score = kind_bias(r.kind);
        std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
            if (a.score != b.score) return a.score > b.score;
            return a.source < b.source;
        });
        if (scoped.prefix.empty() && start) rows.insert(rows.begin(), *start);
        if (!scoped.prefix.empty() && rows.size() > 60) rows.resize(60);
        return rows;
    }

    std::vector<Row> matched;
    for (Row& r : rows)
        if (const auto score = row_score(r, query)) {
            r.score = *score;
            matched.push_back(std::move(r));
        }
    std::stable_sort(matched.begin(), matched.end(), [](const Row& a, const Row& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.source < b.source;
    });
    if (!scoped.prefix.empty()) {
        if (matched.size() > 60) matched.resize(60);
        return matched;
    }
    std::vector<Row> out;
    std::vector<Row> rest;
    if (link) out.push_back(*link);
    const auto take = [&](auto&& want) {
        std::vector<Row> kept;
        for (Row& r : matched)
            if (want(r)) out.push_back(std::move(r));
            else kept.push_back(std::move(r));
        matched = std::move(kept);
    };
    take([&](const Row& r) {
        return r.kind == Kind::Space && folded(r.title) == folded(query);
    });
    take([&](const Row& r) {
        return (r.kind == Kind::Thread || r.kind == Kind::Tab ||
                r.kind == Kind::Child) &&
               strongly_names(r.title, query);
    });
    take([&](const Row& r) {
        return r.kind == Kind::Space &&
               folded(r.title).rfind(folded(query), 0) == 0;
    });
    if (start) out.push_back(*start);
    // Everything else ranked, each everything-kind capped at five on a
    // plain query of two or more characters.
    std::vector<std::pair<Kind, int>> counts;
    for (Row& r : matched) {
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
        out.push_back(std::move(r));
    }
    return out;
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
