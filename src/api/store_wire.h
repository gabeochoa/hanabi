#pragma once

// The generic plugin store contract, as pure values.
//
// A store is an ordinary HTTP service somebody configures by URL. Hanabi
// compiles in no store, no account, and no plugin: this file only knows the
// JSON shapes in docs/STORE_API.md, checks them hard enough that a broken or
// hostile catalog cannot hand the web-view host a surprise, and folds install
// records from this Mac and the store into one answer. The transport lives in
// plugins/plugin_host.cpp; keeping the decisions here is what lets a unit test
// drive them without a network or a window.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"

namespace api::store {

using json = nlohmann::json;

inline constexpr int kApiVersion = 1;
inline constexpr std::size_t kMaxPlugins = 200;
inline constexpr std::size_t kMaxInstalls = 500;
inline constexpr std::size_t kMaxSummary = 500;
inline constexpr std::size_t kMaxDescription = 20000;

enum class Placement { Sidebar, Panel, PictureInPicture };

inline constexpr Placement kPlacements[] = {Placement::Sidebar, Placement::Panel,
                                            Placement::PictureInPicture};

inline const char* placement_id(Placement p) {
    switch (p) {
        case Placement::Sidebar: return "sidebar";
        case Placement::Panel: return "panel";
        case Placement::PictureInPicture: return "picture_in_picture";
    }
    return "panel";
}
inline const char* placement_label(Placement p) {
    switch (p) {
        case Placement::Sidebar: return "Sidebar";
        case Placement::Panel: return "Panel";
        case Placement::PictureInPicture: return "Picture in picture";
    }
    return "Panel";
}
inline std::optional<Placement> placement_of(std::string_view id) {
    if (id == "sidebar") return Placement::Sidebar;
    if (id == "panel") return Placement::Panel;
    if (id == "picture_in_picture") return Placement::PictureInPicture;
    return std::nullopt;
}

// Every capability a plugin may ask for. The list is closed on purpose: an
// unknown permission is one this build cannot explain on a consent page, so
// the plugin that asks for it is refused rather than installed with a promise
// nobody read. docs/PLUGIN_API.md is the author-facing half of this table.
struct PermissionInfo {
    const char* id;
    const char* label;
    const char* detail;
};
inline constexpr PermissionInfo kPermissions[] = {
    {"thread.read", "See the current thread",
     "The id and title of the thread you are looking at. Not its messages."},
    {"theme.read", "Match your theme",
     "Whether Hanabi is dark or light, and the colours it is drawing with."},
    {"storage", "Keep its own notes on this Mac",
     "A small private store for this plugin alone, kept across restarts."},
    {"composer.insert", "Put text in your composer",
     "Only when the plugin asks. Nothing is ever sent for you."},
    {"clipboard.write", "Copy text to the clipboard", "Write only. It cannot read the clipboard."},
    {"ui.toast", "Show short messages in Hanabi", "The same transient bar the app itself uses."},
    {"links.open", "Open web links in your browser", "HTTPS links only, and only when it asks."},
};
inline const PermissionInfo* permission_info(std::string_view id) {
    for (const auto& p : kPermissions)
        if (id == p.id) return &p;
    return nullptr;
}

struct StoreInfo {
    std::string url;  // canonical base URL; this, not the id below, is the identity
    std::string id;
    std::string name;
    std::string description;
    bool install_sync = false;
};

struct Manifest {
    std::string id;
    std::string name;
    std::string version;
    std::string summary;
    std::string description;  // detail only; a catalog row may leave it empty
    std::string author;
    std::string license;
    std::string homepage_url;
    std::string entry_url;  // always absolute by the time a Manifest exists
    std::vector<Placement> placements;
    std::vector<std::string> permissions;
    std::vector<std::string> tags;
    std::int64_t updated_at = 0;  // unix seconds, informational

    [[nodiscard]] bool offers(Placement p) const {
        return std::find(placements.begin(), placements.end(), p) != placements.end();
    }
    [[nodiscard]] bool asks(std::string_view permission) const {
        return std::find(permissions.begin(), permissions.end(), permission) != permissions.end();
    }
};

// One installed plugin, as this Mac keeps it. The manifest snapshot rides
// along so a restart can mount the plugin before -- or entirely without --
// reaching its store, which is also what makes the store being down a
// browsing problem rather than a broken window.
struct Install {
    std::string store_url;
    std::string store_name;
    Manifest manifest;
    std::vector<Placement> placements;              // the ones switched on here
    std::vector<std::string> consented_permissions; // what the consent page granted
    std::int64_t updated_at_ms = 0;
    bool deleted = false;  // a tombstone, so an uninstall can win a sync too

    [[nodiscard]] std::string key() const { return store_url + "\n" + manifest.id; }
    [[nodiscard]] bool shows(Placement p) const {
        return !deleted && consent_covers_manifest() &&
               std::find(placements.begin(), placements.end(), p) != placements.end();
    }
    // An update that asks for more than was granted pauses the plugin until
    // somebody consents again. Silently widening a grant is the one failure a
    // consent page exists to prevent.
    [[nodiscard]] bool consent_covers_manifest() const {
        for (const std::string& p : manifest.permissions)
            if (std::find(consented_permissions.begin(), consented_permissions.end(), p) ==
                consented_permissions.end())
                return false;
        return true;
    }
};

// The record a store syncs. No manifest: the store already owns that, and a
// client meeting a synced install for the first time fetches the detail.
struct SyncRecord {
    std::string plugin_id;
    std::string version;
    std::vector<Placement> placements;
    std::vector<std::string> consented_permissions;
    std::int64_t updated_at_ms = 0;
    bool deleted = false;
};

namespace detail {

inline std::string lower(std::string_view in) {
    std::string out(in);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}
inline std::string trimmed(std::string_view in) {
    std::size_t b = 0, e = in.size();
    while (b < e && std::isspace(static_cast<unsigned char>(in[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(in[e - 1]))) --e;
    return std::string(in.substr(b, e - b));
}
inline std::string str(const json& o, const char* k, std::size_t cap = 4096) {
    if (!o.is_object() || !o.contains(k) || !o[k].is_string()) return {};
    std::string v = trimmed(o[k].get<std::string>());
    if (v.size() > cap) v.resize(cap);
    return v;
}
inline bool loopback(std::string_view host) {
    return host == "127.0.0.1" || host == "localhost" || host == "[::1]" ||
           host.rfind("127.", 0) == 0;
}
struct Parts {
    std::string scheme, authority, host, path;
};
inline std::optional<Parts> absolute(std::string_view raw, bool query_allowed) {
    const std::string url = trimmed(raw);
    if (url.empty() || url.size() > 2048) return std::nullopt;
    for (unsigned char c : url)
        if (c <= ' ' || c == '\\' || c == '#' || c == '"' || c == '<' || c == '>')
            return std::nullopt;
    if (!query_allowed && url.find('?') != std::string::npos) return std::nullopt;
    const std::size_t scheme_end = url.find("://");
    if (scheme_end == std::string::npos) return std::nullopt;
    Parts p;
    p.scheme = lower(std::string_view(url).substr(0, scheme_end));
    if (p.scheme != "https" && p.scheme != "http") return std::nullopt;
    const std::size_t host_start = scheme_end + 3;
    const std::size_t path_start = url.find_first_of("/?", host_start);
    p.authority = lower(std::string_view(url).substr(
        host_start, (path_start == std::string::npos ? url.size() : path_start) - host_start));
    if (p.authority.empty() || p.authority.find('@') != std::string::npos) return std::nullopt;
    p.path = path_start == std::string::npos ? std::string() : url.substr(path_start);
    // Host and an optional port. A bracketed literal keeps its brackets.
    std::string port;
    if (!p.authority.empty() && p.authority.front() == '[') {
        const std::size_t close = p.authority.find(']');
        if (close == std::string::npos) return std::nullopt;
        p.host = p.authority.substr(0, close + 1);
        if (close + 1 < p.authority.size()) {
            if (p.authority[close + 1] != ':') return std::nullopt;
            port = p.authority.substr(close + 2);
        }
    } else {
        const std::size_t colon = p.authority.rfind(':');
        p.host = colon == std::string::npos ? p.authority : p.authority.substr(0, colon);
        if (colon != std::string::npos) port = p.authority.substr(colon + 1);
        if (p.host.find(':') != std::string::npos) return std::nullopt;
    }
    if (p.host.empty()) return std::nullopt;
    if (!port.empty()) {
        if (port.size() > 5 ||
            !std::all_of(port.begin(), port.end(),
                         [](unsigned char c) { return std::isdigit(c) != 0; }))
            return std::nullopt;
        const int n = std::stoi(port);
        if (n < 1 || n > 65535) return std::nullopt;
    } else if (p.authority.back() == ':') {
        return std::nullopt;
    }
    // Plain HTTP is for a store on this Mac. Anything farther away carries
    // install records and plugin code, and neither belongs in clear text.
    if (p.scheme == "http" && !loopback(p.host)) return std::nullopt;
    return p;
}
inline bool valid_id(std::string_view id) {
    if (id.empty() || id.size() > 128) return false;
    if (!std::isalnum(static_cast<unsigned char>(id.front()))) return false;
    return std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.';
    });
}
inline std::vector<Placement> placements(const json& o, const char* k) {
    std::vector<Placement> out;
    if (!o.is_object() || !o.contains(k) || !o[k].is_array()) return out;
    for (const json& v : o[k]) {
        if (!v.is_string()) continue;
        if (const auto p = placement_of(v.get<std::string>());
            p && std::find(out.begin(), out.end(), *p) == out.end())
            out.push_back(*p);
    }
    // Registry order, not the store's: toggles shouldn't move between visits.
    std::sort(out.begin(), out.end(),
              [](Placement a, Placement b) { return static_cast<int>(a) < static_cast<int>(b); });
    return out;
}
inline std::optional<std::vector<std::string>> permissions(const json& o, const char* k) {
    std::vector<std::string> out;
    if (!o.contains(k)) return out;
    if (!o[k].is_array() || o[k].size() > 32) return std::nullopt;
    for (const json& v : o[k]) {
        if (!v.is_string() || permission_info(v.get<std::string>()) == nullptr)
            return std::nullopt;
        const std::string id = v.get<std::string>();
        if (std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
    }
    return out;
}
inline std::vector<std::string> strings(const json& o, const char* k, std::size_t max,
                                        std::size_t cap) {
    std::vector<std::string> out;
    if (!o.is_object() || !o.contains(k) || !o[k].is_array()) return out;
    for (const json& v : o[k]) {
        if (out.size() >= max) break;
        if (!v.is_string()) continue;
        std::string s = trimmed(v.get<std::string>());
        if (s.empty() || s.size() > cap) continue;
        if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(std::move(s));
    }
    return out;
}
inline json placement_json(const std::vector<Placement>& in) {
    json out = json::array();
    for (Placement p : in) out.push_back(placement_id(p));
    return out;
}

}  // namespace detail

// A configured store base URL, canonicalized, or nothing. The canonical form
// is the store's identity everywhere -- installs, storage, de-duplication --
// so a trailing slash in one place can't become a second copy of a store.
inline std::optional<std::string> canonical_store_url(std::string_view raw) {
    const auto p = detail::absolute(raw, /*query_allowed=*/false);
    if (!p) return std::nullopt;
    std::string path = p->path;
    while (!path.empty() && path.back() == '/') path.pop_back();
    if (path.find("//") != std::string::npos) return std::nullopt;
    return p->scheme + "://" + p->authority + path;
}

inline std::string origin_of(std::string_view url) {
    const auto p = detail::absolute(url, /*query_allowed=*/true);
    return p ? p->scheme + "://" + p->authority : std::string();
}

// A plugin entry or homepage, resolved against its store. Relative paths hang
// off the store base (a leading slash off its origin, the convention the HTTP
// backend already uses); an absolute URL has to pass the same transport rule
// as a store, so a catalog can't point a web view at clear-text code.
inline std::optional<std::string> resolve_url(const std::string& base, std::string_view raw) {
    const std::string value = detail::trimmed(raw);
    if (value.empty() || value.size() > 2048) return std::nullopt;
    if (value.find("://") != std::string::npos) {
        const auto p = detail::absolute(value, /*query_allowed=*/true);
        if (!p) return std::nullopt;
        return p->scheme + "://" + p->authority + (p->path.empty() ? "/" : p->path);
    }
    for (unsigned char c : value)
        if (c <= ' ' || c == '\\' || c == '#' || c == '"' || c == '<' || c == '>')
            return std::nullopt;
    if (value.rfind("//", 0) == 0) return std::nullopt;  // a scheme-relative host is another host
    if (value.front() == '/') return origin_of(base) + value;
    return base + "/" + value;
}

// Percent-encode one path segment (a plugin id is already restricted, but the
// transport shouldn't have to know that to be safe).
inline std::string segment(std::string_view in) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : in) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 15]);
        }
    }
    return out;
}

inline std::optional<StoreInfo> parse_store(const json& j, const std::string& url) {
    if (!j.is_object() || j.value("api_version", 0) != kApiVersion) return std::nullopt;
    StoreInfo s;
    s.url = url;
    s.id = detail::str(j, "id", 128);
    s.name = detail::str(j, "name", 120);
    s.description = detail::str(j, "description", kMaxSummary);
    if (!detail::valid_id(s.id) || s.name.empty()) return std::nullopt;
    if (j.contains("capabilities") && j["capabilities"].is_object())
        s.install_sync = j["capabilities"].value("install_sync", false);
    return s;
}

inline std::optional<Manifest> parse_manifest(const json& j, const std::string& store_url) {
    if (!j.is_object()) return std::nullopt;
    if (j.contains("api_version") && j.value("api_version", 0) != kApiVersion)
        return std::nullopt;
    Manifest m;
    m.id = detail::str(j, "id", 128);
    m.name = detail::str(j, "name", 120);
    m.version = detail::str(j, "version", 64);
    m.summary = detail::str(j, "summary", kMaxSummary);
    m.description = detail::str(j, "description", kMaxDescription);
    m.author = detail::str(j, "author", 120);
    m.license = detail::str(j, "license", 64);
    if (!detail::valid_id(m.id) || m.name.empty() || m.version.empty() || m.summary.empty())
        return std::nullopt;
    const auto entry = resolve_url(store_url, detail::str(j, "entry_url", 2048));
    if (!entry) return std::nullopt;
    m.entry_url = *entry;
    if (const std::string home = detail::str(j, "homepage_url", 2048); !home.empty())
        if (const auto resolved = resolve_url(store_url, home)) m.homepage_url = *resolved;
    m.placements = detail::placements(j, "placements");
    if (m.placements.empty()) return std::nullopt;
    const auto permissions = detail::permissions(j, "permissions");
    if (!permissions) return std::nullopt;
    m.permissions = *permissions;
    m.tags = detail::strings(j, "tags", 12, 40);
    if (j.contains("updated_at") && j["updated_at"].is_number_integer())
        m.updated_at = std::max<std::int64_t>(0, j["updated_at"].get<std::int64_t>());
    return m;
}

struct Catalog {
    std::vector<Manifest> plugins;
    int rejected = 0;  // rows this build couldn't stand behind, counted not hidden
    bool truncated = false;
};

inline std::optional<Catalog> parse_catalog(const json& j, const std::string& store_url) {
    if (!j.is_object() || !j.contains("plugins") || !j["plugins"].is_array()) return std::nullopt;
    Catalog out;
    out.truncated = j.value("truncated", false) || j["plugins"].size() > kMaxPlugins;
    for (const json& row : j["plugins"]) {
        if (out.plugins.size() >= kMaxPlugins) break;
        auto m = parse_manifest(row, store_url);
        if (!m || std::any_of(out.plugins.begin(), out.plugins.end(),
                              [&](const Manifest& held) { return held.id == m->id; })) {
            ++out.rejected;
            continue;
        }
        out.plugins.push_back(std::move(*m));
    }
    return out;
}

inline std::optional<SyncRecord> parse_sync_record(const json& j) {
    if (!j.is_object()) return std::nullopt;
    SyncRecord r;
    r.plugin_id = detail::str(j, "plugin_id", 128);
    r.version = detail::str(j, "version", 64);
    if (!detail::valid_id(r.plugin_id)) return std::nullopt;
    if (!j.contains("updated_at_ms") || !j["updated_at_ms"].is_number_integer())
        return std::nullopt;
    r.updated_at_ms = j["updated_at_ms"].get<std::int64_t>();
    if (r.updated_at_ms < 0) return std::nullopt;
    r.placements = detail::placements(j, "placements");
    const auto permissions = detail::permissions(j, "consented_permissions");
    if (!permissions) return std::nullopt;
    r.consented_permissions = *permissions;
    r.deleted = j.value("deleted", false);
    return r;
}

inline std::optional<std::vector<SyncRecord>> parse_installs(const json& j) {
    if (!j.is_object() || !j.contains("installs") || !j["installs"].is_array())
        return std::nullopt;
    std::vector<SyncRecord> out;
    for (const json& row : j["installs"]) {
        if (out.size() >= kMaxInstalls) break;
        if (auto r = parse_sync_record(row)) out.push_back(std::move(*r));
    }
    return out;
}

inline json sync_record_json(const SyncRecord& r) {
    return {{"plugin_id", r.plugin_id},
            {"version", r.version},
            {"placements", detail::placement_json(r.placements)},
            {"consented_permissions", r.consented_permissions},
            {"updated_at_ms", r.updated_at_ms},
            {"deleted", r.deleted}};
}
inline SyncRecord sync_record_of(const Install& i) {
    return {i.manifest.id, i.manifest.version, i.placements, i.consented_permissions,
            i.updated_at_ms, i.deleted};
}

// Dotted numbers compared as numbers, with a plain string answer for anything
// else. Only "is the catalog newer than what I installed" reads this, and a
// version this can't order shouldn't invent an update.
inline int compare_versions(std::string_view a, std::string_view b) {
    const auto parts = [](std::string_view v) {
        std::vector<long long> out;
        std::size_t at = 0;
        while (at <= v.size()) {
            const std::size_t dot = v.find('.', at);
            const std::string_view piece =
                v.substr(at, dot == std::string_view::npos ? v.size() - at : dot - at);
            if (piece.empty() || piece.size() > 9 ||
                !std::all_of(piece.begin(), piece.end(),
                             [](unsigned char c) { return std::isdigit(c) != 0; }))
                return std::vector<long long>{};
            out.push_back(std::stoll(std::string(piece)));
            if (dot == std::string_view::npos) break;
            at = dot + 1;
        }
        return out;
    };
    const auto x = parts(a), y = parts(b);
    if (x.empty() || y.empty()) return a == b ? 0 : (a < b ? -1 : 1);
    for (std::size_t i = 0; i < std::max(x.size(), y.size()); ++i) {
        const long long xv = i < x.size() ? x[i] : 0;
        const long long yv = i < y.size() ? y[i] : 0;
        if (xv != yv) return xv < yv ? -1 : 1;
    }
    return 0;
}

// Every word has to land somewhere -- name, summary, author, tags, id -- the
// way a person narrowing a catalog expects a second word to behave.
inline bool matches(const Manifest& m, std::string_view query) {
    const std::string q = detail::lower(detail::trimmed(query));
    if (q.empty()) return true;
    std::string hay = detail::lower(m.id + " " + m.name + " " + m.summary + " " + m.author);
    for (const std::string& t : m.tags) hay += " " + detail::lower(t);
    std::size_t at = 0;
    while (at < q.size()) {
        while (at < q.size() && std::isspace(static_cast<unsigned char>(q[at]))) ++at;
        std::size_t end = at;
        while (end < q.size() && !std::isspace(static_cast<unsigned char>(q[end]))) ++end;
        if (end > at && hay.find(q.substr(at, end - at)) == std::string::npos) return false;
        at = end;
    }
    return true;
}

// Which of two records for one plugin stands. Newer wins; on a tie a
// tombstone wins, because resurrecting something somebody removed is worse
// than leaving it removed.
inline bool record_wins(const SyncRecord& candidate, const SyncRecord& held) {
    if (candidate.updated_at_ms != held.updated_at_ms)
        return candidate.updated_at_ms > held.updated_at_ms;
    return candidate.deleted && !held.deleted;
}

struct Merge {
    std::vector<SyncRecord> apply;  // store records this Mac should adopt
    std::vector<SyncRecord> push;   // local records the store hasn't seen win
};

// One store's sync, decided whole before any request is made.
inline Merge merge_installs(const std::vector<Install>& local, const std::string& store_url,
                            const std::vector<SyncRecord>& remote) {
    std::map<std::string, SyncRecord> mine, theirs;
    for (const Install& i : local)
        if (i.store_url == store_url) mine[i.manifest.id] = sync_record_of(i);
    for (const SyncRecord& r : remote) {
        const auto held = theirs.find(r.plugin_id);
        if (held == theirs.end() || record_wins(r, held->second)) theirs[r.plugin_id] = r;
    }
    Merge out;
    for (const auto& [id, r] : theirs) {
        const auto held = mine.find(id);
        if (held == mine.end() || record_wins(r, held->second)) out.apply.push_back(r);
    }
    for (const auto& [id, r] : mine) {
        const auto held = theirs.find(id);
        if (held == theirs.end() || record_wins(r, held->second)) out.push.push_back(r);
    }
    return out;
}

// ---- what this Mac persists -------------------------------------------------

inline json manifest_json(const Manifest& m) {
    return {{"api_version", kApiVersion},
            {"id", m.id},
            {"name", m.name},
            {"version", m.version},
            {"summary", m.summary},
            {"description", m.description},
            {"author", m.author},
            {"license", m.license},
            {"homepage_url", m.homepage_url},
            {"entry_url", m.entry_url},
            {"placements", detail::placement_json(m.placements)},
            {"permissions", m.permissions},
            {"tags", m.tags},
            {"updated_at", m.updated_at}};
}

inline std::string encode_installs(const std::vector<Install>& installs) {
    json out = json::array();
    for (const Install& i : installs)
        out.push_back({{"store_url", i.store_url},
                       {"store_name", i.store_name},
                       {"manifest", manifest_json(i.manifest)},
                       {"placements", detail::placement_json(i.placements)},
                       {"consented_permissions", i.consented_permissions},
                       {"updated_at_ms", i.updated_at_ms},
                       {"deleted", i.deleted}});
    return out.dump();
}

// Bounded and revalidated on the way in, through the same parser a catalog
// goes through: a hand-edited settings file gets no more trust than a store.
inline std::vector<Install> decode_installs(const std::string& text) {
    std::vector<Install> out;
    const json j = json::parse(text, nullptr, false);
    if (!j.is_array()) return out;
    for (const json& row : j) {
        if (out.size() >= kMaxInstalls || !row.is_object()) break;
        const auto url = canonical_store_url(detail::str(row, "store_url", 2048));
        if (!url || !row.contains("manifest")) continue;
        auto manifest = parse_manifest(row["manifest"], *url);
        if (!manifest) continue;
        Install i;
        i.store_url = *url;
        i.store_name = detail::str(row, "store_name", 120);
        i.manifest = std::move(*manifest);
        for (Placement p : detail::placements(row, "placements"))
            if (i.manifest.offers(p)) i.placements.push_back(p);
        const auto permissions = detail::permissions(row, "consented_permissions");
        if (!permissions) continue;
        i.consented_permissions = *permissions;
        if (row.contains("updated_at_ms") && row["updated_at_ms"].is_number_integer())
            i.updated_at_ms = std::max<std::int64_t>(0, row["updated_at_ms"].get<std::int64_t>());
        i.deleted = row.value("deleted", false);
        if (std::any_of(out.begin(), out.end(),
                        [&](const Install& held) { return held.key() == i.key(); }))
            continue;
        out.push_back(std::move(i));
    }
    return out;
}

}  // namespace api::store
