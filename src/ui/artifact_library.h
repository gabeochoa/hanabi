#pragma once

// The Artifacts library's model: one record per artifact a conversation
// showed, gathered only from transcripts this client actually holds.
//
// That boundary is the honest one. The parity audit names a per-session
// reachable-artifacts route, but neither it nor the reference sheets state
// the answer's shape, and a parser invented from a route alone would be a
// guess wearing a feature's clothes. What IS verified is already here: the
// artifact events the journal folds into transcript rows, and the content
// read that opens one. So the library reads open and recent transcripts
// first and, only when the reader asks for more, walks the transcripts this
// Mac has cached, newest conversation first. A conversation nobody has read
// on this Mac simply isn't in it, and the pane says so rather than calling
// the result "all artifacts".
//
// Pure and header-only: folding, kinds, search and sorts are unit-tested
// without a window, and the pane makes no membership decision of its own.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../api/types.h"

namespace hanabi::artifact_library {

struct Entry {
    std::string session;
    std::string conversation;  // the conversation's title, for the card
    std::string title;         // what the row called it, else the file
    std::int64_t at = 0;       // when it was shown; 0 = the row didn't say
    api::ArtifactRef ref;
    bool operator==(const Entry&) const = default;
};

enum class Kind { Images, Docs, Video, Code, Other };
enum class Sort { Newest, Oldest, Name, Type, Session };

// The kinds the chips offer, in the reference's order. Other has no chip:
// an archive or a clip of audio shows while no chip is lit, and inventing a
// fifth chip the reference doesn't draw would be furniture of our own.
inline constexpr Kind kChipKinds[] = {Kind::Images, Kind::Docs, Kind::Video,
                                      Kind::Code};

inline std::string_view kind_name(Kind k) {
    switch (k) {
        case Kind::Images: return "Images";
        case Kind::Docs: return "Docs";
        case Kind::Video: return "Video";
        case Kind::Code: return "Code";
        case Kind::Other: return "Other";
    }
    return "Other";
}

inline std::string_view sort_name(Sort s) {
    switch (s) {
        case Sort::Newest: return "Newest";
        case Sort::Oldest: return "Oldest";
        case Sort::Name: return "Name";
        case Sort::Type: return "Type";
        case Sort::Session: return "Session";
    }
    return "Newest";
}

namespace detail {

inline std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

inline std::string extension(std::string_view file) {
    const std::size_t slash = file.find_last_of('/');
    const std::string_view name =
        slash == std::string_view::npos ? file : file.substr(slash + 1);
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string_view::npos || dot + 1 >= name.size() || dot == 0)
        return {};
    return lower(name.substr(dot + 1));
}

inline bool one_of(std::string_view v, std::initializer_list<std::string_view> all) {
    return std::find(all.begin(), all.end(), v) != all.end();
}

}  // namespace detail

// A card's type, decided from the filename and the declared type before any
// bytes are read. The filename goes first where it speaks plainly, because
// production coerces a page and a PDF to octet-stream and serves Markdown
// as text/plain -- trusting the header alone would file a report under
// nothing and a video under Docs.
inline Kind kind_of(const api::ArtifactRef& ref) {
    const std::string ext = detail::extension(ref.file);
    const std::string mime = detail::lower(ref.media_type);
    if (detail::one_of(ext, {"png", "jpg", "jpeg", "gif", "webp", "bmp", "svg",
                             "heic", "tif", "tiff"}) ||
        mime.rfind("image/", 0) == 0)
        return Kind::Images;
    if (detail::one_of(ext, {"mp4", "mov", "webm", "m4v", "mkv"}) ||
        mime.rfind("video/", 0) == 0)
        return Kind::Video;
    if (detail::one_of(ext,
                       {"py", "cpp", "cc", "c", "h", "hpp", "js", "ts", "tsx",
                        "jsx", "swift", "zig", "rs", "go", "java", "kt", "rb",
                        "php", "sh", "bash", "zsh", "sql", "css", "scss", "hack",
                        "ml", "scala", "pl", "lua", "r", "diff", "patch"}))
        return Kind::Code;
    if (detail::one_of(ext, {"md", "markdown", "txt", "text", "pdf", "csv",
                             "tsv", "json", "ipynb", "html", "htm", "doc",
                             "docx", "rtf", "log", "yaml", "yml", "toml",
                             "xlsx", "pptx", "xml"}) ||
        mime.rfind("text/", 0) == 0 || mime == "application/pdf" ||
        mime == "application/json")
        return Kind::Docs;
    return Kind::Other;
}

// What the tile says: the extension a reader recognizes, else the declared
// subtype, else nothing worth printing. Never the whole mime string.
inline std::string type_label(const api::ArtifactRef& ref) {
    std::string ext = detail::extension(ref.file);
    if (ext.empty()) {
        const std::size_t slash = ref.media_type.find('/');
        if (slash != std::string::npos) ext = detail::lower(ref.media_type.substr(slash + 1));
        if (const std::size_t plus = ext.find('+'); plus != std::string::npos)
            ext = ext.substr(plus + 1);
        if (ext == "octet-stream" || ext == "plain") ext.clear();
    }
    for (char& c : ext)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    if (ext.size() > 8) ext = ext.substr(0, 8);
    return ext;
}

// One conversation's artifacts. One record per artifact: the newest showing
// wins, so a re-shown version replaces the row it used to be and a hide that
// landed after the last showing takes it out entirely -- a library that
// resurrects what the transcript hid is worse than no library. Rows carry
// their shown seq where the journal gave one; the transcript's own order
// breaks the ties a hand-built fixture leaves.
inline std::vector<Entry> collect(const api::Session& s) {
    std::map<std::string, std::pair<std::pair<std::int64_t, std::size_t>, Entry>> best;
    std::set<std::string> hidden;
    for (std::size_t i = 0; i < s.messages.size(); ++i) {
        const api::Message& m = s.messages[i];
        if (m.kind != api::EventKind::Artifact || m.artifact().id.empty()) continue;
        const auto rank = std::pair(m.artifact().shown_seq, i);
        auto it = best.find(m.artifact().id);
        if (it != best.end() && it->second.first > rank) continue;
        if (m.artifact().hidden) {
            hidden.insert(m.artifact().id);
            best.erase(m.artifact().id);
            // Keep the hide's rank, so an older page arriving later in the
            // same transcript can't put the row back.
            best.emplace(m.artifact().id, std::pair(rank, Entry{}));
            continue;
        }
        hidden.erase(m.artifact().id);
        Entry e;
        e.session = s.summary.id;
        e.conversation = s.summary.title;
        e.title = (m.subtitle == m.artifact().id && !m.artifact().file.empty())
                      ? m.artifact().file
                      : m.subtitle;
        if (e.title.empty())
            e.title = m.artifact().file.empty() ? m.artifact().id : m.artifact().file;
        e.at = m.created_at;
        e.ref = m.artifact();
        // Fetch state belongs to the transcript row, not the library: a
        // card that carried a stale failure would refuse to open what the
        // row itself retries.
        e.ref.fetch = api::ArtifactFetch::Idle;
        e.ref.unavailable_reason.clear();
        best[m.artifact().id] = {rank, std::move(e)};
    }
    std::vector<Entry> out;
    for (auto& [id, held] : best)
        if (!hidden.count(id) && !held.second.ref.id.empty())
            out.push_back(std::move(held.second));
    return out;
}

// Held transcripts over cached ones, a whole conversation at a time. The
// conversation is the unit on purpose: merging artifact by artifact would
// let a cached copy resurrect a row the live fold has since hidden.
inline std::vector<Entry> merge(std::vector<Entry> cached,
                                const std::vector<Entry>& held,
                                const std::set<std::string>& heldSessions) {
    std::vector<Entry> out;
    for (Entry& e : cached)
        if (!heldSessions.count(e.session)) out.push_back(std::move(e));
    out.insert(out.end(), held.begin(), held.end());
    return out;
}

struct Filter {
    std::string query;
    std::set<Kind> kinds;  // empty = every kind
    Sort sort = Sort::Newest;
};

// Search covers the title, the filename, the type and the conversation, a
// word at a time and every word required, so "csv pricing" finds the table
// in the pricing thread rather than everything either word touches.
inline bool keeps(const Entry& e, const Filter& f) {
    if (!f.kinds.empty() && !f.kinds.count(kind_of(e.ref))) return false;
    const std::string hay = detail::lower(e.title + "\n" + e.ref.file + "\n" +
                                          type_label(e.ref) + "\n" +
                                          e.ref.media_type + "\n" + e.conversation);
    std::string word;
    const auto flush = [&] {
        const bool ok = word.empty() || hay.find(word) != std::string::npos;
        word.clear();
        return ok;
    };
    for (char c : detail::lower(f.query)) {
        if (c == ' ' || c == '\t' || c == '\n') {
            if (!flush()) return false;
        } else {
            word.push_back(c);
        }
    }
    return flush();
}

inline std::vector<Entry> apply(std::vector<Entry> entries, const Filter& f) {
    std::erase_if(entries, [&](const Entry& e) { return !keeps(e, f); });
    const auto byName = [](const Entry& a, const Entry& b) {
        const std::string an = detail::lower(a.title), bn = detail::lower(b.title);
        if (an != bn) return an < bn;
        if (a.session != b.session) return a.session < b.session;
        return a.ref.id < b.ref.id;
    };
    std::sort(entries.begin(), entries.end(), [&](const Entry& a, const Entry& b) {
        switch (f.sort) {
            case Sort::Newest:
                // A row that never said when goes last either way, rather
                // than reading as the oldest thing there is.
                if ((a.at == 0) != (b.at == 0)) return b.at == 0;
                if (a.at != b.at) return a.at > b.at;
                return byName(a, b);
            case Sort::Oldest:
                if ((a.at == 0) != (b.at == 0)) return b.at == 0;
                if (a.at != b.at) return a.at < b.at;
                return byName(a, b);
            case Sort::Name: return byName(a, b);
            case Sort::Type: {
                const std::string at = type_label(a.ref), bt = type_label(b.ref);
                if (at != bt) return at < bt;
                return byName(a, b);
            }
            case Sort::Session: {
                const std::string ac = detail::lower(a.conversation);
                const std::string bc = detail::lower(b.conversation);
                if (ac != bc) return ac < bc;
                if (a.at != b.at) return a.at > b.at;
                return byName(a, b);
            }
        }
        return byName(a, b);
    });
    return entries;
}

// Scope, sort and kinds as the settings file keeps them. Unknown words read
// as the default rather than refusing the pane, the way every other stored
// choice here behaves.
inline std::string_view sort_key(Sort s) {
    switch (s) {
        case Sort::Newest: return "newest";
        case Sort::Oldest: return "oldest";
        case Sort::Name: return "name";
        case Sort::Type: return "type";
        case Sort::Session: return "session";
    }
    return "newest";
}
inline Sort sort_from(std::string_view s) {
    if (s == "oldest") return Sort::Oldest;
    if (s == "name") return Sort::Name;
    if (s == "type") return Sort::Type;
    if (s == "session") return Sort::Session;
    return Sort::Newest;
}
inline std::string kinds_key(const std::set<Kind>& kinds) {
    std::string out;
    for (Kind k : kChipKinds)
        if (kinds.count(k)) {
            if (!out.empty()) out += ',';
            out += detail::lower(kind_name(k));
        }
    return out;
}
inline std::set<Kind> kinds_from(std::string_view s) {
    std::set<Kind> out;
    for (Kind k : kChipKinds) {
        const std::string word = detail::lower(kind_name(k));
        std::size_t at = 0;
        while (at <= s.size()) {
            const std::size_t comma = s.find(',', at);
            const std::string_view part =
                s.substr(at, comma == std::string_view::npos ? std::string_view::npos
                                                              : comma - at);
            if (part == word) out.insert(k);
            if (comma == std::string_view::npos) break;
            at = comma + 1;
        }
    }
    return out;
}

}  // namespace hanabi::artifact_library
