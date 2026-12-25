#pragma once

// What one Browser tab names, without naming an address.
//
// A web page is an ordinary tab now, so the layout document has to be able
// to hold several pages from one configured panel and several copies of the
// same page. It does that with this payload and nothing else:
//
//   notes                       the panel's own address
//   notes;l:spaces              one of its configured links
//   notes;l:spaces;n:2          another copy of that link
//   notes;p:/thread/abc         the page a copy was actually on
//   notes;n:2;p:/thread/abc     another copy of that page
//
// The panel id and the link id are the local file's ids. The address itself
// never reaches the layout: a link is resolved through the file again at
// launch, and a copied page carries only a same-origin path, with no query
// or fragment for a sign-in code to hide in. Everything here is pure, so a
// unit test can hold the refusals to the same standard as the round trip --
// a hand-edited layout shouldn't be able to aim a panel at another origin,
// spell one tab two ways, or put a megabyte in a tab id.

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::web_panel {

// The path cap keeps a whole payload inside the surface id's own 512
// characters, however long the panel id beside it is.
inline constexpr std::size_t kMaxPath = 320;
inline constexpr int kMaxInstance = 999;

// The local file's id shape, which the endpoint parser already requires of
// a panel: a link takes the same one, so both can ride in a payload without
// either of them carrying a separator.
[[nodiscard]] inline bool valid_id(std::string_view id) {
    if (id.empty() || id.size() > 64) return false;
    return std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
               (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    });
}

// An absolute path on a panel's own origin, and nothing wider. A leading
// pair of slashes would read as another host to anything that resolved it
// as an address, a backslash is a slash to some parsers and not others, and
// a query or fragment is exactly where a sign-in callback keeps its code.
// The panel's own configured address may carry all of that, because it's
// the reader's link in the reader's file. A route under it may not.
[[nodiscard]] inline bool valid_path(std::string_view path) {
    if (path.empty() || path.size() > kMaxPath || path.front() != '/')
        return false;
    if (path.size() > 1 && path[1] == '/') return false;
    const auto hex = [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') ||
               (c >= 'a' && c <= 'f');
    };
    static constexpr std::string_view kPunctuation = "/-._~!$&'()*+,;=:@";
    for (std::size_t i = 0; i < path.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(path[i]);
        if (c == '%') {
            if (i + 2 >= path.size() ||
                !hex(static_cast<unsigned char>(path[i + 1])) ||
                !hex(static_cast<unsigned char>(path[i + 2])))
                return false;
            i += 2;
            continue;
        }
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            kPunctuation.find(static_cast<char>(c)) != std::string_view::npos)
            continue;
        return false;
    }
    return true;
}

struct Payload {
    std::string panel;
    std::string link;   // empty: the panel itself, or a copied path
    int instance = 1;   // 1 is unspelled, so a tab has one spelling
    std::string path;   // same-origin, and never beside a link
    bool operator==(const Payload&) const = default;
};

[[nodiscard]] inline bool valid_payload(const Payload& payload) {
    return valid_id(payload.panel) &&
           (payload.link.empty() || valid_id(payload.link)) &&
           payload.instance >= 1 && payload.instance <= kMaxInstance &&
           (payload.path.empty() || valid_path(payload.path)) &&
           (payload.link.empty() || payload.path.empty());
}

[[nodiscard]] inline std::optional<std::string> encode_payload(
    const Payload& payload) {
    if (!valid_payload(payload)) return std::nullopt;
    std::string out = payload.panel;
    if (!payload.link.empty()) out += ";l:" + payload.link;
    if (payload.instance > 1) out += ";n:" + std::to_string(payload.instance);
    // The path goes last and takes the rest, because a path may carry the
    // semicolons the fields before it use as separators.
    if (!payload.path.empty()) out += ";p:" + payload.path;
    return out;
}

// Strict on purpose: fields in their one order, each at most once, an
// instance spelled the way the encoder spells it. A payload this refuses
// leaves its tab in the layout saying the panel isn't in the file, which
// is a better answer than guessing at a page.
[[nodiscard]] inline std::optional<Payload> parse_payload(std::string_view text) {
    Payload out;
    const std::size_t first = text.find(';');
    out.panel = std::string(text.substr(0, first));
    std::size_t at = first == std::string_view::npos ? text.size() : first;
    bool seen_link = false;
    bool seen_instance = false;
    while (at < text.size()) {
        const std::string_view rest = text.substr(at);
        const auto field = [&](std::string_view name) -> std::optional<std::string_view> {
            if (!rest.starts_with(name)) return std::nullopt;
            const std::string_view value = rest.substr(name.size());
            const std::size_t end = value.find(';');
            at += name.size() +
                  (end == std::string_view::npos ? value.size() : end);
            return value.substr(0, end);
        };
        if (!seen_link && !seen_instance) {
            if (const auto value = field(";l:")) {
                if (value->empty()) return std::nullopt;
                out.link = std::string(*value);
                seen_link = true;
                continue;
            }
        }
        if (!seen_instance) {
            if (const auto value = field(";n:")) {
                if (value->empty() || value->size() > 3 || value->front() == '0')
                    return std::nullopt;
                int instance = 0;
                for (const char c : *value) {
                    if (c < '0' || c > '9') return std::nullopt;
                    instance = instance * 10 + (c - '0');
                }
                // One is the unspelled first copy, not a second spelling of it.
                if (instance < 2 || instance > kMaxInstance) return std::nullopt;
                out.instance = instance;
                seen_instance = true;
                continue;
            }
        }
        if (rest.starts_with(";p:")) {
            if (rest.size() == 3) return std::nullopt;
            out.path = std::string(rest.substr(3));
            at = text.size();
            continue;
        }
        return std::nullopt;
    }
    if (!valid_payload(out)) return std::nullopt;
    return out;
}

// The next copy nobody is holding. The base itself comes first, so asking
// for another copy of a page that isn't open opens that page rather than
// its second copy, and a closed middle copy leaves its number to reuse.
[[nodiscard]] inline std::optional<Payload> fresh_instance(
    Payload base, const std::vector<Payload>& open) {
    base.instance = 1;
    if (!valid_payload(base)) return std::nullopt;
    for (int instance = 1; instance <= kMaxInstance; ++instance) {
        base.instance = instance;
        if (std::find(open.begin(), open.end(), base) == open.end()) return base;
    }
    return std::nullopt;
}

// --- Origins --------------------------------------------------------------
// Only as much address reading as a panel needs: where its routes hang, and
// whether the page a view ended up on is still that panel's own. The local
// file's parser is the strict one; this only has to refuse a shape it can't
// split safely.

[[nodiscard]] inline std::optional<std::string> origin_of(std::string_view url) {
    const std::size_t scheme_end = url.find("://");
    if (scheme_end == std::string_view::npos) return std::nullopt;
    const std::string_view scheme = url.substr(0, scheme_end);
    if (scheme != "https" && scheme != "http") return std::nullopt;
    const std::size_t host_start = scheme_end + 3;
    const std::size_t path_start = url.find_first_of("/?#", host_start);
    const std::string_view authority = url.substr(
        host_start, (path_start == std::string_view::npos ? url.size()
                                                           : path_start) -
                        host_start);
    if (authority.empty() || authority.find('@') != std::string_view::npos ||
        authority.find_first_of(" \t\r\n\\\"<>") != std::string_view::npos)
        return std::nullopt;
    return std::string(url.substr(0, host_start + authority.size()));
}

// A configured address's own path, for telling whether a view is still on
// the page it opened. Not validated: the reader's link may go as deep as
// they pasted it, and this is only a comparison.
[[nodiscard]] inline std::string path_of(std::string_view url) {
    const auto origin = origin_of(url);
    if (!origin) return {};
    const std::string_view rest = url.substr(origin->size());
    const std::string_view path = rest.substr(0, rest.find_first_of("?#"));
    return path.empty() ? std::string("/") : std::string(path);
}

[[nodiscard]] inline std::optional<std::string> entry_url(std::string_view configured,
                                                           std::string_view path) {
    const auto origin = origin_of(configured);
    if (!origin || !valid_path(path)) return std::nullopt;
    return *origin + std::string(path);
}

// The path a mounted view is on, when that page still belongs to the panel.
// The view hands over a redacted address -- scheme, host and path, never a
// query -- and a sign-in may have carried it to somebody else's origin, in
// which case a copy opens the configured page instead of following it.
[[nodiscard]] inline std::optional<std::string> same_origin_path(
    std::string_view configured, std::string_view current) {
    const auto mine = origin_of(configured);
    const auto theirs = origin_of(current);
    if (!mine || !theirs || mine->size() != theirs->size()) return std::nullopt;
    const auto lower = [](unsigned char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    };
    for (std::size_t i = 0; i < mine->size(); ++i)
        if (lower(static_cast<unsigned char>((*mine)[i])) !=
            lower(static_cast<unsigned char>((*theirs)[i])))
            return std::nullopt;
    std::string path = path_of(current);
    // A query or fragment on a redacted address means it wasn't one, and a
    // path with a space in it was decoded on its way here. Neither is a
    // route this program should write into a layout.
    if (current.find_first_of("?#") != std::string_view::npos ||
        !valid_path(path))
        return std::nullopt;
    return path;
}

}  // namespace hanabi::web_panel
