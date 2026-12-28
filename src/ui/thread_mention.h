#pragma once

// `@` in the composer: pointing this message at another thread by name (the
// reference's 0.8.4 thread mentions).
//
// WHAT A MENTION BECOMES ON THE WIRE is the thread's canonical web URL,
// `<web base>/<id>`, and nothing else -- the reference's rule, for its three
// reasons: the id is in it, so the agent (and a reader with a browser) can act
// on it; the title is never on the wire, so a rename leaves no stale copy; and
// a private thread's name cannot leak into a message others can read. So a
// build with no web base configured offers no picker: it has nothing honest to
// write.
//
// The query is the TAIL of the draft: the last `@`, which must open a word
// (draft start or after whitespace, so `person@example.test` and `foo@bar` stay
// text), followed by at most 64 characters whose first is not a space. Spaces
// after that are part of the query (thread names have them); what stops a
// query running into the sentence is having no match left, which closes the
// picker by itself.
//
// Rows: root threads only (a sub-agent belongs to its run), never the thread
// being written in. A bare `@` offers the freshest; a query ranks title-starts,
// then word-starts, then contains, freshest first inside a rung. A thread the
// draft already names keeps its row, marked.
//
// Pure: the catalog, the clock and the web base come in as arguments.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../api/spaces_wire.h"
#include "../api/catalog_packed.h"
#include "../api/types.h"
#include "../ecs/plain_preview.h"
#include "../util/format.h"

namespace hanabi::mention {

inline constexpr std::size_t kMaxQuery = 64;
inline constexpr std::size_t kMaxBare = 8;
inline constexpr std::size_t kMaxMatches = 10;

inline bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

// Where the open `@query` starts, or nullopt when the draft has none.
inline std::optional<std::size_t> span_start(std::string_view draft) {
    const std::size_t at = draft.rfind('@');
    if (at == std::string_view::npos) return std::nullopt;
    if (at > 0 && !is_space(draft[at - 1])) return std::nullopt;
    const std::string_view q = draft.substr(at + 1);
    if (q.size() > kMaxQuery) return std::nullopt;
    if (!q.empty() && is_space(q.front())) return std::nullopt;
    return at;
}

inline std::optional<std::string> query(std::string_view draft) {
    const auto at = span_start(draft);
    if (!at) return std::nullopt;
    return std::string(draft.substr(*at + 1));
}

inline std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

// 0 = the title starts with the query, 1 = a word does, 2 = it is in there
// somewhere, -1 = not at all. Every occurrence counts, best rung wins.
inline int rank(std::string_view title, std::string_view needleLower) {
    if (needleLower.empty()) return 0;
    if (needleLower.size() > title.size()) return -1;
    // Case folds in place. Lowering every title in the catalog to ask
    // whether it holds the needle was a string a row a keystroke.
    const auto fold = [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    };
    int best = -1;
    for (std::size_t at = 0; at + needleLower.size() <= title.size(); ++at) {
        if (fold(title[at]) != needleLower.front()) continue;
        bool ok = true;
        for (std::size_t j = 1; j < needleLower.size() && ok; ++j)
            ok = fold(title[at + j]) == needleLower[j];
        if (!ok) continue;
        int r = 2;
        if (at == 0) r = 0;
        else {
            const unsigned char p = static_cast<unsigned char>(title[at - 1]);
            r = (std::isalnum(p) != 0) ? 2 : 1;
        }
        if (best < 0 || r < best) best = r;
        if (best == 0) break;
    }
    return best;
}

// What a row calls a thread: its own name, or -- for one with none yet -- the
// first line of what it carries, so an untitled thread is still a row you can
// pick (the reference's 0.8.5).
template <typename Session>
inline std::string row_title(const Session& s) {
    // "(untitled)" is the journal parse's own placeholder for a row with no
    // title and no status subject (summary_from_row), so it counts as none.
    const std::string_view t = fmtutil::display_title_view(s.title);
    if (!t.empty() && t != "(untitled)") return std::string(t);
    // Plain, the way every other preview label reads it: an untitled
    // thread shouldn't offer its markdown as its name. Still the first
    // line that carries words, since a name is a line and not a preview.
    std::size_t at = 0;
    while (at <= s.preview.size()) {
        const std::string_view preview(s.preview);
        const std::size_t nl = preview.find('\n', at);
        const std::string line(preview.substr(
            at, nl == std::string_view::npos ? nl : nl - at));
        if (const std::string& p = ecs::plain_preview(line); !p.empty())
            return p;
        if (nl == std::string_view::npos) break;
        at = nl + 1;
    }
    return "Untitled thread";
}

// The reference a pick writes, with the trailing space that separates it
// from whatever comes next. "" when no web base can spell it.
inline std::string link_for(const std::string& webBase, const std::string& id) {
    std::string base = webBase;
    while (!base.empty() && (base.back() == '/' || base.back() == ' ')) base.pop_back();
    if (base.rfind("https://", 0) != 0 && base.rfind("http://", 0) != 0) return {};
    return base + "/" + id;
}

inline std::string completed(std::string_view draft, const std::string& link) {
    const auto at = span_start(draft);
    if (!at || link.empty()) return std::string(draft);
    return std::string(draft.substr(0, *at)) + link + " ";
}

// Whether the draft already carries exactly this reference, bounded at both
// ends by a non-word character or the draft's edge.
inline bool names(std::string_view draft, const std::string& link) {
    if (link.empty()) return false;
    const auto word = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
    };
    for (std::size_t at = draft.find(link); at != std::string_view::npos;
         at = draft.find(link, at + 1)) {
        const bool leftOk = at == 0 || !word(draft[at - 1]);
        const std::size_t end = at + link.size();
        const bool rightOk = end == draft.size() || !word(draft[end]);
        if (leftOk && rightOk) return true;
    }
    return false;
}

struct Row {
    std::string id;
    std::string title;
    int64_t updated_at = 0;
    bool archived = false;
    bool alreadyNamed = false;
    bool space = false;  // a Space: a pick writes `space:<id> `
};

inline constexpr std::size_t kMaxSpaces = 5;

// What a Space pick writes (the reference's spelling); "" for an id that is
// not an person_id, which is then never offered.
inline std::string space_reference(const std::string& id) {
    return api::spaces::valid_id(id) ? "space:" + id : std::string();
}

template <class IsArchived>
std::vector<Row> rows(
    const std::vector<api::SessionSummary>& sessions, std::string_view draft,
    const std::string& webBase, const std::string& excludeId,
    IsArchived&& isArchived, const std::vector<api::spaces::Space>& spaces = {},
    const std::function<void(const std::function<void(
                                 const api::catalog_packed::Probe&)>&)>&
        coldScan = {}) {
    std::vector<Row> out;
    const auto q = query(draft);
    if (!q) return out;
    // Threads need a web base to be spelled; Spaces do not.
    const bool threadsOk = !link_for(webBase, "x").empty();
    const std::string needle = lower(*q);
    struct Ranked {
        int rank;
        std::size_t order;
        Row row;
    };
    // Ten rows are the whole answer, so selection holds ten. A broad
    // query used to build an owned row for every match in the catalog,
    // sort them, and keep the first screenful; a bare `@` did it for
    // the catalog entire. Scan order breaks equal rank and clock, the
    // way the stable sort this replaces did.
    const std::size_t cap = needle.empty() ? kMaxBare : kMaxMatches;
    std::vector<Ranked> found;
    std::size_t order = 0;
    const auto before = [](int ar, std::int64_t at, std::size_t ao,
                           const Ranked& b) {
        if (ar != b.rank) return ar < b.rank;
        if (at != b.row.updated_at) return at > b.row.updated_at;
        return ao < b.order;
    };
    const auto consider = [&](const auto& s) {
        const std::size_t mine = order++;
        if (!s.parent_id.empty() || s.id == excludeId || s.id.empty()) return;
        // Nobody mentions an unattended run (the reference's 0.8.6).
        if (api::origin::is_automation_born(s.origin_application, s.title,
                                            s.title_is_human))
            return;
        const std::string_view shown = fmtutil::display_title_view(s.title);
        std::string generated;
        if (shown.empty() || shown == "(untitled)") generated = row_title(s);
        const std::string_view title =
            generated.empty() ? shown : std::string_view(generated);
        const int k = needle.empty() ? 0 : rank(title, needle);
        if (k < 0) return;
        std::size_t slot = found.size();
        if (found.size() >= cap) {
            slot = 0;
            for (std::size_t i = 1; i < found.size(); ++i)
                if (before(found[slot].rank, found[slot].row.updated_at,
                           found[slot].order, found[i]))
                    slot = i;
            if (!before(k, s.updated_at, mine, found[slot])) return;
        }
        Row r;
        r.id = s.id;
        r.title = title;
        r.updated_at = s.updated_at;
        r.archived = isArchived(s);
        // The composer holds a pick as a chip token until the send spells
        // the URL, so either form means this draft already points there.
        r.alreadyNamed = names(draft, link_for(webBase, r.id)) ||
                         draft.find("[thread:" + r.id) != std::string_view::npos;
        if (slot == found.size())
            found.push_back({k, mine, std::move(r)});
        else
            found[slot] = {k, mine, std::move(r)};
    };
    if (threadsOk) {
        for (const api::SessionSummary& s : sessions) consider(s);
        if (coldScan) coldScan(consider);
    }
    std::sort(found.begin(), found.end(), [&](const Ranked& a, const Ranked& b) {
        return before(a.rank, a.row.updated_at, a.order, b);
    });
    for (auto& f : found) out.push_back(std::move(f.row));
    // SPACES after the threads: the Space list's own order at a bare
    // `@`, the same three rungs for a query.
    std::vector<Ranked> sp;
    for (const api::spaces::Space& s : spaces) {
        if (space_reference(s.id).empty() || s.name.empty()) continue;
        const int k = rank(s.name, needle);
        if (k < 0) continue;
        Row r;
        r.id = s.id;
        // Not the emoji: no loaded face draws one (afterhours_gaps.md #48).
        r.title = s.name;
        r.space = true;
        r.alreadyNamed = names(draft, space_reference(s.id));
        sp.push_back({needle.empty() ? 0 : k, sp.size(), std::move(r)});
    }
    std::stable_sort(sp.begin(), sp.end(),
                     [](const Ranked& a, const Ranked& b) { return a.rank < b.rank; });
    for (std::size_t i = 0; i < sp.size() && i < kMaxSpaces; ++i)
        out.push_back(std::move(sp[i].row));
    return out;
}

// THREAD REFERENCES IN TEXT: every bare `<web base>/<session id>` -- what a
// pick writes, and what the web app's own links look like. A URL that runs on
// into more path, a query or a fragment is not a bare reference and is left
// alone; neither is one glued to a word before it.
struct Found {
    std::size_t off = 0;
    std::size_t len = 0;
    std::string id;
};
inline bool id_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_';
}
// The one prefix a thread reference may be read under: the configured web
// base. A generic client has no reason to believe another host names the
// same threads, so it doesn't carry a list of deployment aliases.
inline std::vector<std::string> readable_prefixes(const std::string& webBase) {
    const std::string configured = link_for(webBase, "");
    return configured.empty() ? std::vector<std::string>{}
                              : std::vector<std::string>{configured};
}

inline std::vector<Found> find_threads(const std::string& text, const std::string& webBase) {
    std::vector<Found> out;
    for (const std::string& base : readable_prefixes(webBase)) {
        for (std::size_t at = text.find(base); at != std::string::npos;
             at = text.find(base, at + 1)) {
            if (at > 0 && id_char(text[at - 1])) continue;
            std::size_t j = at + base.size();
            while (j < text.size() && id_char(text[j])) ++j;
            if (j == at + base.size()) continue;
            // More path, a query, or a fragment is not a bare reference.
            if (j < text.size() && (text[j] == '/' || text[j] == '?' || text[j] == '#')) continue;
            out.push_back({at, j - at, text.substr(at + base.size(), j - at - base.size())});
            at = j - 1;
        }
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const Found& a, const Found& b) { return a.off < b.off; });
    return out;
}

// THE DISPLAY HALF (the reference's iss-xxxx): a thread reference is DRAWN as
// "@<title>", resolved against the catalogue as it stands now -- the wire keeps
// the bare URL, so a rename is never stale and no title is ever sent. Only a
// thread this client holds is named (`titleOf` answers "" otherwise), so the
// display cannot show a name the reader could not already see; an unresolved
// one stays its URL. `labels` are the drawn names in order, for finding their
// spans in the final body; `signature` changes whenever any drawn name does,
// for the measurement cache key.
struct Titled {
    std::string text;
    std::vector<std::pair<std::string, std::string>> labels;  // label, session id
    std::string signature;
};
template <class TitleOf>
Titled titled(const std::string& text, const std::string& webBase, TitleOf&& titleOf) {
    Titled out;
    const auto refs = find_threads(text, webBase);
    if (refs.empty()) {
        out.text = text;
        return out;
    }
    std::size_t at = 0;
    for (const Found& f : refs) {
        out.text.append(text, at, f.off - at);
        const std::string title = titleOf(f.id);
        if (title.empty()) {
            out.text.append(text, f.off, f.len);
        } else {
            const std::string label = "@" + title;
            out.text += label;
            out.labels.emplace_back(label, f.id);
            out.signature += f.id;
            out.signature += '=';
            out.signature += title;
            out.signature += '\x1f';
        }
        at = f.off + f.len;
    }
    out.text.append(text, at, std::string::npos);
    return out;
}

}  // namespace hanabi::mention
