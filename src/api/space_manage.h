#pragma once

// Space settings (the reference's SpaceSettingsSheet + SpaceMembers
// + SpaceManage + PeopleSearch, iss-xxxx / iss-xxxx;
// reference_gaps.md D10): one Space's roster, the viewer's own person_id, the people
// search the member picker runs, and the server's seven Space writes -- rename,
// icon, visibility, add member, remove member (and leave: the same mutation
// naming yourself), change role, archive.
//
// THE SERVER IS THE AUTHORIZATION. Every write is the server's own mutation,
// admin-gated server-side, sent as the viewer over the web app's /api/graphql.
// The catalog's `if_viewer_can_administer` decides which
// CONTROLS are offered, never what is allowed: a refusal is rendered in the
// server's words. Nothing here decides who may do what.
//
// Every value travels as a GraphQL VARIABLE; the documents are constants.
//
// Pure: bodies and parses only. No fetch runs here.

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"
#include "spaces_wire.h"

namespace api::space_manage {

using json = nlohmann::json;

inline constexpr const char* kSurface = "journal";
inline constexpr int kRosterPage = 100;

// ---- The roster ------------------------------------------------------------

struct Member {
    std::string id;    // the encoded graph node id: a row identity only
    std::string person_id;  // the raw employee person_id ("" = no Person arm: drawn, not actionable)
    std::string name;
    std::string role;  // ADMIN / OWNER / MEMBER / SUBSCRIBER, untyped
    bool operator==(const Member&) const = default;
};

// ADMIN and OWNER are the same authority spelled two ways (a Space
// administered directly vs one backed by a team) -- one predicate, the web's
// iss-xxxx fix carried across.
inline bool is_admin_role(std::string_view role) { return role == "ADMIN" || role == "OWNER"; }

// The Space-scoped root, aliased back to the old key so the parser below
// did not move. The generic root this used to read through is refused on a
// cache miss, which made Space settings dead on a cold read; the writes
// never went through it and are unchanged.
inline constexpr const char* kRosterDoc =
    "query HanabiSpaceMembers($spaceId: ID!) { space_by_id(space_id: $spaceId) { "
    "team_members(first: 100) { count edges { role node { id name ... on Person { person_id } } } } } }";

inline std::string roster_body(const std::string& spaceId) {
    return json{{"query_text", kRosterDoc}, {"variables", json{{"spaceId", spaceId}}.dump()}}.dump();
}

struct Roster {
    std::vector<Member> members;
    int total = 0;  // the server's own count, which can exceed one page
};

// Admins first, then by name (case-insensitive), then by id.
inline void order(std::vector<Member>& m) {
    const auto lower = [](const std::string& s) {
        std::string o;
        o.reserve(s.size());
        for (char c : s) o += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return o;
    };
    std::stable_sort(m.begin(), m.end(), [&](const Member& a, const Member& b) {
        const bool aa = is_admin_role(a.role), ba = is_admin_role(b.role);
        if (aa != ba) return aa;
        const std::string la = lower(a.name), lb = lower(b.name);
        if (la != lb) return la < lb;
        return a.id < b.id;
    });
}

inline std::optional<Roster> parse_roster(const json& data) {
    if (!data.is_object() || !data.contains("space_by_id") ||
        !data["space_by_id"].is_object())
        return std::nullopt;
    const json& p = data["space_by_id"];
    if (!p.contains("team_members") || !p["team_members"].is_object()) return std::nullopt;
    const json& team = p["team_members"];
    Roster r;
    if (team.contains("edges") && team["edges"].is_array())
        for (const json& e : team["edges"]) {
            if (!e.is_object() || !e.contains("node") || !e["node"].is_object()) continue;
            const json& n = e["node"];
            const std::string id = n.contains("id") && n["id"].is_string() ? n["id"].get<std::string>() : "";
            if (id.empty()) continue;
            Member m;
            m.id = id;
            const std::string person_id =
                n.contains("person_id") && n["person_id"].is_string() ? n["person_id"].get<std::string>() : "";
            m.person_id = spaces::valid_id(person_id) ? person_id : "";  // a malformed one cannot name a member
            m.name = n.contains("name") && n["name"].is_string() ? n["name"].get<std::string>() : "";
            m.role = e.contains("role") && e["role"].is_string() ? e["role"].get<std::string>() : "";
            r.members.push_back(std::move(m));
        }
    r.total = team.contains("count") && team["count"].is_number_integer()
                  ? team["count"].get<int>()
                  : static_cast<int>(r.members.size());
    order(r.members);
    return r;
}

// ---- Who the viewer is (Leave names yourself) ------------------------------

inline constexpr const char* kViewerDoc =
    "query HanabiViewerPersonId { viewer { user { id } } }";
inline std::string viewer_body() { return json{{"query_text", kViewerDoc}}.dump(); }
inline std::string parse_viewer(const json& data) {
    if (!data.is_object() || !data.contains("viewer")) return {};
    const json& v = data["viewer"];
    if (!v.is_object() || !v.contains("user") || !v["user"].is_object()) return {};
    const json& u = v["user"];
    const std::string id =
        u.contains("id") && u["id"].is_string() ? u["id"].get<std::string>() : "";
    return spaces::valid_id(id) ? id : std::string();
}

// ---- The people search (Add someone by name) -------------------------------

struct Person {
    std::string person_id;
    std::string name;
    std::string subtitle;
    bool operator==(const Person&) const = default;
};

inline constexpr std::size_t kMinQuery = 2;
inline constexpr int kMaxPeople = 6;

inline bool worth_searching(std::string_view q) {
    std::size_t n = 0;
    for (char c : q)
        if (!std::isspace(static_cast<unsigned char>(c))) ++n;
    return n >= kMinQuery;
}

// the companion graph prefix-matches the final token only from three characters, so a
// short last token is closed with a space ("DJ" finds nobody, "DJ " finds DJ);
// a long one is left alone (closing it would stop it prefix-matching).
inline std::string normalize_query(const std::string& raw) {
    if (raw.empty() || std::isspace(static_cast<unsigned char>(raw.back()))) return raw;
    std::size_t start = raw.find_last_of(" \t\n");
    start = start == std::string::npos ? 0 : start + 1;
    const std::size_t last = raw.size() - start;
    return last > 0 && last < 3 ? raw + " " : raw;
}

inline constexpr const char* kPeopleDoc =
    "query HanabiPeopleSearch($query: String!, $types: [PeopleSearchType], $filter: "
    "String, $first: Int) { people_search(query: $query) { results(of_type: $types, "
    "filter: $filter, first: $first) { nodes { person_id title subtitle } } } }";

inline std::string people_body(const std::string& raw) {
    const json vars{{"query", normalize_query(raw)},
                    {"types", json::array({"PERSON"})},
                    {"filter", "PEOPLE_ONLY"},
                    {"first", kMaxPeople}};
    return json{{"query_text", kPeopleDoc}, {"variables", vars.dump()}}.dump();
}

// A node with no usable person_id, or no name, is dropped: a search row exists to be
// picked.
inline std::optional<std::vector<Person>> parse_people(const json& data) {
    if (!data.is_object() || !data.contains("people_search")) return std::nullopt;
    const json& q = data["people_search"];
    if (!q.is_object() || !q.contains("results") || !q["results"].is_object()) return std::nullopt;
    std::vector<Person> out;
    const json& r = q["results"];
    if (r.contains("nodes") && r["nodes"].is_array())
        for (const json& n : r["nodes"]) {
            if (!n.is_object()) continue;
            const std::string person_id = n.contains("person_id") && n["person_id"].is_string() ? n["person_id"].get<std::string>() : "";
            const std::string name = n.contains("title") && n["title"].is_string() ? n["title"].get<std::string>() : "";
            if (!spaces::valid_id(person_id) || name.empty()) continue;
            out.push_back({person_id, name,
                           n.contains("subtitle") && n["subtitle"].is_string() ? n["subtitle"].get<std::string>() : ""});
        }
    return out;
}

// ---- A person's photo ------------------------------------------------------
// The web client's avatar: the companion graph's `profile_picture`, asked for at the
// size it is drawn (the 20pt circle, doubled), by person_id. The answer is a
// SIGNED scontent URL that expires in days, so the URL is used once and the
// IMAGE is what is kept (on disk, a day). The image needs no credential -- the
// signature is the authorization -- and only an public HTTPS host is fetched.

inline constexpr int kPhotoPx = 40;
inline constexpr const char* kPhotoDoc =
    "query HanabiOtherPhoto($id: String!, $size: Int!) { person("
    "id: $id) { profile_picture(height: $size, width: $size) { uri } } }";

inline std::string photo_body(const std::string& person_id) {
    return json{{"query_text", kPhotoDoc}, {"variables", json{{"id", person_id}, {"size", kPhotoPx}}.dump()}}.dump();
}
// The field's object -> the uri ("" = this person has no picture).
inline std::string parse_photo_uri(const json& person) {
    if (!person.is_object() || !person.contains("profile_picture") || !person["profile_picture"].is_object())
        return {};
    const json& p = person["profile_picture"];
    return p.contains("uri") && p["uri"].is_string() ? p["uri"].get<std::string>() : std::string();
}
// HTTPS on a public-looking host only. The companion returns a signed URL,
// but Hanabi still won't turn that answer into a request to localhost, an IP
// literal, or a bare intranet-style name.
inline bool photo_url_ok(const std::string& uri, std::string* host, std::string* path) {
    const std::string scheme = "https://";
    if (uri.rfind(scheme, 0) != 0) return false;
    const auto slash = uri.find('/', scheme.size());
    const std::string h = uri.substr(scheme.size(), slash == std::string::npos ? std::string::npos : slash - scheme.size());
    if (h.empty() || h.find('@') != std::string::npos || h.find(':') != std::string::npos ||
        h.find('.') == std::string::npos || h == "localhost" ||
        (h.size() > 10 && h.compare(h.size() - 10, 10, ".localhost") == 0))
        return false;
    bool ip = true;
    for (char c : h) ip = ip && ((c >= '0' && c <= '9') || c == '.');
    if (ip) return false;
    if (host) *host = h;
    if (path) *path = slash == std::string::npos ? "/" : uri.substr(slash);
    return true;
}
// The monogram drawn until (or instead of) a photo: the name's first letter.
inline std::string initial_of(const std::string& name) {
    for (char c : name)
        if (std::isalnum(static_cast<unsigned char>(c)))
            return std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    return "?";
}

// ---- The writes ------------------------------------------------------------

enum class Write { Rename, Emoji, Visibility, AddMember, RemoveMember, Leave, Role, Archive };

struct Request {
    std::string body;
    const char* field = "";  // the response key that says the write happened
};

inline constexpr const char* kRenameDoc =
    "mutation HanabiRenameSpace($data: UpdateSpaceData!) { "
    "update_space(data: $data) { space { id name } } }";
inline constexpr const char* kEmojiDoc =
    "mutation HanabiSetSpaceEmoji($data: SetSpaceEmojiData!) { "
    "set_space_emoji(data: $data) { space { id emoji } } }";
inline constexpr const char* kVisibilityDoc =
    "mutation HanabiSetSpaceVisibility($data: SetSpaceVisibilityData!) { "
    "set_space_visibility(data: $data) { space { id visibility } } }";
inline constexpr const char* kAddMemberDoc =
    "mutation HanabiAddSpaceMember($data: AddSpaceMemberData!) { "
    "add_space_member(data: $data) { space { id } } }";
inline constexpr const char* kRemoveMemberDoc =
    "mutation HanabiRemoveSpaceMember($data: RemoveSpaceMemberData!) { "
    "remove_space_member(data: $data) { space { id } } }";
inline constexpr const char* kRoleDoc =
    "mutation HanabiSetSpaceMemberRole($data: SetSpaceMembershipData!) { "
    "set_space_membership(data: $data) { membership { role } } }";
inline constexpr const char* kArchiveDoc =
    "mutation HanabiArchiveSpace($data: ArchiveSpaceData!) { "
    "archive_space(data: $data) { space { id is_archived } } }";

namespace detail {
inline std::string with(const char* doc, const json& data) {
    return json{{"query_text", doc}, {"variables", json{{"data", data}}.dump()}}.dump();
}
}  // namespace detail

inline Request rename(const std::string& space, const std::string& name) {
    return {detail::with(kRenameDoc, {{"space_id", space}, {"name", name}, {"surface", kSurface}}),
            "update_space"};
}
// An empty icon CLEARS it and travels as null (the field is a nullable String).
inline Request set_emoji(const std::string& space, const std::string& emoji) {
    return {detail::with(kEmojiDoc, {{"space_id", space},
                                     {"surface", kSurface},
                                     {"emoji", emoji.empty() ? json() : json(emoji)}}),
            "set_space_emoji"};
}
inline Request set_visibility(const std::string& space, const std::string& visibility) {
    return {detail::with(kVisibilityDoc, {{"space_id", space}, {"visibility", visibility}}),
            "set_space_visibility"};
}
inline Request add_member(const std::string& space, const std::string& person_id) {
    return {detail::with(kAddMemberDoc, {{"space_id", space}, {"member", person_id}, {"role", "MEMBER"}}),
            "add_space_member"};
}
inline Request remove_member(const std::string& space, const std::string& person_id) {
    return {detail::with(kRemoveMemberDoc, {{"space_id", space}, {"member", person_id}}),
            "remove_space_member"};
}
// The role write names its inputs distinctly, because deployments don't
// all spell this one the way the other membership writes go.
inline Request set_role(const std::string& space, const std::string& person_id, bool admin) {
    return {detail::with(kRoleDoc, {{"role_space_id", space}, {"role_member_id", person_id}, {"role", admin ? "ADMIN" : "MEMBER"}}),
            "set_space_membership"};
}
inline Request archive(const std::string& space) {
    return {detail::with(kArchiveDoc, {{"space_id", space}, {"surface", kSurface}}),
            "archive_space"};
}

// What a write's payload (the field's object) says the server stored, or nullopt
// when the payload does not show the write happened. Rename / visibility
// answer the stored value; an icon may be stored empty (a clear); archive is
// only true when is_archived comes back TRUE.
inline std::optional<std::string> stored(Write w, const json& payload) {
    if (!payload.is_object()) return std::nullopt;
    if (w == Write::Role) {
        if (!payload.contains("membership") || !payload["membership"].is_object())
            return std::nullopt;
        const json& m = payload["membership"];
        if (!m.contains("role") || !m["role"].is_string() || m["role"].get<std::string>().empty())
            return std::nullopt;
        return m["role"].get<std::string>();
    }
    if (!payload.contains("space") || !payload["space"].is_object()) return std::nullopt;
    const json& p = payload["space"];
    const auto str = [&](const char* k) -> std::optional<std::string> {
        if (!p.contains(k) || !p[k].is_string() || p[k].get<std::string>().empty()) return std::nullopt;
        return p[k].get<std::string>();
    };
    switch (w) {
        case Write::Rename: return str("name");
        case Write::Visibility: return str("visibility");
        case Write::Emoji:
            if (!p.contains("id") || !p["id"].is_string()) return std::nullopt;
            return p.contains("emoji") && p["emoji"].is_string() ? p["emoji"].get<std::string>() : std::string();
        case Write::Archive:
            if (p.contains("is_archived") && p["is_archived"].is_boolean() && p["is_archived"].get<bool>())
                return std::string("archived");
            return std::nullopt;
        case Write::AddMember:
        case Write::RemoveMember:
        case Write::Leave: return std::string();
        case Write::Role: break;
    }
    return std::nullopt;
}

// ---- What a reader is told -------------------------------------------------

inline const char* fallback(Write w) {
    switch (w) {
        case Write::Rename: return "Could not rename this Space.";
        case Write::Emoji: return "Could not change this Space's icon.";
        case Write::Visibility: return "Could not change who can see this Space.";
        case Write::AddMember: return "Could not add that person to this Space.";
        case Write::RemoveMember: return "Could not remove that person from this Space.";
        case Write::Leave: return "Could not leave this Space.";
        case Write::Role: return "Could not change that person's role.";
        case Write::Archive: return "Could not archive this Space.";
    }
    return "That change did not go through.";
}

// The server's message, from Hanabi's failure string: the part in the
// trailing parentheses ("no data.<field> (<message>)"), else the whole string.
inline std::string server_words(const std::string& error) {
    const auto open = error.find(" (");
    if (open != std::string::npos && !error.empty() && error.back() == ')')
        return error.substr(open + 2, error.size() - open - 3);
    return error;
}

namespace detail {
inline std::string lower(std::string_view s) {
    std::string o;
    for (char c : s) o += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return o;
}
}  // namespace detail

// The web's own lists (SpaceRefusal): a refusal vs an outage, and the companion graph's
// operator envelope, which a reader must never be shown.
inline bool is_denial(std::string_view message) {
    const std::string l = detail::lower(message);
    for (const char* w : {"permission", "denied", "not allowed", "unauthorized", "privacy", "admin"})
        if (l.find(w) != std::string::npos) return true;
    return false;
}
inline bool is_operator_envelope(std::string_view message) {
    const std::string l = detail::lower(message);
    return l.find("field implementation threw an exception") != std::string::npos ||
           l.find("owned by operators") != std::string::npos;
}

// The sentence a failed write shows: the server's own words when they are
// worth showing, else this write's sentence.
inline std::string refusal(Write w, const std::string& error) {
    const std::string words = server_words(error);
    const bool transport = words.rfind("memory HTTP", 0) == 0 || words.rfind("memory unreachable", 0) == 0 ||
                           words == "no success/result envelope" || words == "not JSON" ||
                           words.rfind("no data.", 0) == 0;
    if (words.empty() || is_operator_envelope(words) || transport) return fallback(w);
    return words;
}

// A SENSITIVE Space can never be shown to the whole company: the control locks
// rather than offering a refusal the server is sure to give.
inline bool visibility_locked(const spaces::Space& s) { return s.sensitivity == "SENSITIVE"; }

}  // namespace api::space_manage
