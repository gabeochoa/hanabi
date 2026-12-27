#include "backend_endpoints.h"

#include "store_wire.h"
#include "../core/web_panel_payload.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include "../../vendor/nlohmann/json.hpp"

namespace api {
namespace fs = std::filesystem;
namespace {

using json = nlohmann::json;

bool has_space(const std::string& s) {
    return std::any_of(s.begin(), s.end(), [](unsigned char c) {
        return std::isspace(c) != 0;
    });
}

// A bare host, optionally host:port, matching what the socket client and
// scripts/run_live.sh already require. A pasted URL is the likely typo, and
// catching it here names the field instead of leaving a socket that never
// opens.
bool bare_host(const std::string& s, bool port_allowed = true) {
    if (s.empty() || s.size() > 253) return false;
    if (s.find_first_of(" /?#@\t\r\n") != std::string::npos) return false;
    const std::size_t colon = s.rfind(':');
    if (colon == std::string::npos) return true;
    if (!port_allowed || colon == 0 || colon + 1 == s.size()) return false;
    if (s.find(':') != colon) return false;  // no bracketed literals here
    const std::string port = s.substr(colon + 1);
    if (port.size() > 5 ||
        !std::all_of(port.begin(), port.end(), [](unsigned char c) {
            return std::isdigit(c) != 0;
        }))
        return false;
    const int n = std::stoi(port);
    return n >= 1 && n <= 65535;
}

bool http_url(const std::string& s) {
    const bool scheme = s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0;
    return scheme && !has_space(s) && s.find("://") + 3 < s.size();
}

bool endpoint_id(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '.' || c == '_' || c == '-';
    });
}

// A machine on the reader's own Tailscale network: a `*.ts.net` name,
// or an address in 100.64/10, the carrier-grade NAT range Tailscale
// hands its nodes. Plain http to one of these isn't plain http across
// the internet -- the tunnel under it is already encrypted and already
// authenticated, which is the same reason a loopback address gets the
// exception. Exactly that range, though. 100.63 and 100.128 are
// ordinary addresses on the far side of it, and a name that merely
// ends in the right letters without a label of its own isn't a node.
bool tailscale_host(const std::string& lower) {
    constexpr std::string_view suffix = ".ts.net";
    if (lower.size() > suffix.size() &&
        lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) == 0) {
        const std::string_view labels(lower.data(),
                                      lower.size() - suffix.size());
        std::size_t from = 0;
        while (from <= labels.size()) {
            const std::size_t dot = labels.find('.', from);
            const std::string_view label = labels.substr(
                from, (dot == std::string_view::npos ? labels.size() : dot) -
                          from);
            if (label.empty() || label.front() == '-' || label.back() == '-' ||
                !std::all_of(label.begin(), label.end(), [](unsigned char c) {
                    return std::isalnum(c) != 0 || c == '-';
                }))
                return false;
            if (dot == std::string_view::npos) return true;
            from = dot + 1;
        }
        return false;
    }
    std::size_t from = 0;
    int parts[4] = {};
    for (int part = 0; part < 4; ++part) {
        const std::size_t dot = lower.find('.', from);
        if ((part < 3) != (dot != std::string::npos)) return false;
        const std::string piece = lower.substr(
            from, (dot == std::string::npos ? lower.size() : dot) - from);
        if (piece.empty() || piece.size() > 3 ||
            !std::all_of(piece.begin(), piece.end(),
                         [](unsigned char c) { return std::isdigit(c) != 0; }))
            return false;
        parts[part] = std::stoi(piece);
        if (parts[part] > 255) return false;
        from = dot + 1;
    }
    return parts[0] == 100 && parts[1] >= 64 && parts[1] <= 127;
}

// A page a web panel may open. The store validator can't answer this one,
// because it refuses fragments and a shared link often carries one. What
// stays refused: credentials in the address, anything that isn't https
// (plain http on this Mac excepted, for a local page), and characters no
// address contains. Chat providers take the same rule with one addition:
// their Butterfly may be another of the reader's own machines, reached
// over Tailscale by its node name or its 100.64/10 address, and making
// that demand a certificate would make the private network the one
// place the app doesn't just work. Panels don't get the addition,
// because a browser view holding its own login is a different promise.
bool web_panel_url(const std::string& url, bool allow_tailscale = false) {
    if (url.empty() || url.size() > 2048) return false;
    for (unsigned char c : url)
        if (c <= ' ' || c == '\\' || c == '"' || c == '<' || c == '>') return false;
    const std::size_t scheme_end = url.find("://");
    if (scheme_end == std::string::npos) return false;
    const std::string scheme = url.substr(0, scheme_end);
    if (scheme != "https" && scheme != "http") return false;
    const std::size_t host_start = scheme_end + 3;
    const std::size_t path_start = url.find_first_of("/?#", host_start);
    const std::string authority =
        url.substr(host_start, (path_start == std::string::npos ? url.size()
                                                                  : path_start) -
                                   host_start);
    if (authority.empty() || authority.find('@') != std::string::npos) return false;
    std::string host = authority;
    if (!authority.empty() && authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string::npos) return false;
        host = authority.substr(0, close + 1);
        if (close + 1 < authority.size() &&
            (authority[close + 1] != ':' || !bare_host("h" + authority.substr(close + 1))))
            return false;
    } else {
        if (!bare_host(authority)) return false;
        host = authority.substr(0, authority.rfind(':'));
    }
    if (host.empty()) return false;
    std::string lower = host;
    for (char& c : lower) c = static_cast<char>(std::tolower((unsigned char)c));
    const bool loopback = lower == "localhost" || lower == "[::1]" ||
                          lower.rfind("127.", 0) == 0;
    return scheme == "https" || loopback ||
           (allow_tailscale && tailscale_host(lower));
}

bool loopback_url(const std::string& url) {
    // web_panel_url has already judged the shape by the time this runs.
    // Plain http only survives that check on this Mac, and an https
    // address naming this Mac is still this Mac.
    const std::size_t start = url.find("://");
    if (start == std::string::npos) return false;
    const std::size_t from = start + 3;
    const std::size_t end = url.find_first_of("/?#", from);
    std::string authority =
        url.substr(from, (end == std::string::npos ? url.size() : end) - from);
    std::string host = authority;
    if (!authority.empty() && authority.front() == '[') {
        const std::size_t close = authority.find(']');
        host = close == std::string::npos ? authority
                                          : authority.substr(0, close + 1);
    } else if (const std::size_t colon = authority.rfind(':');
               colon != std::string::npos) {
        host = authority.substr(0, colon);
    }
    std::string lower = host;
    for (char& c : lower) c = static_cast<char>(std::tolower((unsigned char)c));
    if (lower == "localhost" || lower == "[::1]") return true;
    // A hostname that merely starts with those digits isn't this Mac.
    std::size_t from_part = 0;
    for (int part = 0; part < 4; ++part) {
        const std::size_t dot = lower.find('.', from_part);
        if ((part < 3) != (dot != std::string::npos)) return false;
        const std::string piece = lower.substr(
            from_part, (dot == std::string::npos ? lower.size() : dot) - from_part);
        if (piece.empty() || piece.size() > 3 ||
            !std::all_of(piece.begin(), piece.end(),
                         [](unsigned char c) { return std::isdigit(c) != 0; }) ||
            (part == 0 && piece != "127"))
            return false;
        from_part = dot + 1;
    }
    return true;
}

std::string where(const std::string& path, const std::string& what) {
    return ".settings.json: " + what + " (" + path + ")";
}

void add_candidate(std::vector<fs::path>& out, fs::path path) {
    if (path.empty()) return;
    std::error_code ec;
    fs::path normal = fs::weakly_canonical(path, ec);
    if (!ec) path = std::move(normal);
    if (std::find(out.begin(), out.end(), path) == out.end())
        out.push_back(std::move(path));
}

std::optional<fs::path> repo_root(fs::path from) {
    std::error_code ec;
    if (from.empty()) return std::nullopt;
    from = fs::weakly_canonical(from, ec);
    for (fs::path at = from;; at = at.parent_path()) {
        if (fs::exists(at / ".git", ec)) return at;
        if (at.parent_path() == at) return std::nullopt;
    }
}

fs::path executable_parent() {
#ifdef __APPLE__
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) == 0) {
        std::error_code ec;
        fs::path resolved = fs::weakly_canonical(path.c_str(), ec);
        return (ec ? fs::path(path.c_str()) : resolved).parent_path();
    }
#endif
    std::error_code ec;
    fs::path self = fs::read_symlink("/proc/self/exe", ec);
    return ec ? fs::path{} : self.parent_path();
}

}  // namespace

journal::AuthConfig BackendEndpoint::auth_config() const {
    journal::AuthConfig cfg;
    cfg.proxy_host = proxy_host;
    cfg.proxy_port = proxy_port;
    cfg.mint_host = mint_host;
    cfg.verifier = verifier;
    cfg.host = host;
    cfg.validity_secs = validity_secs;
    cfg.app_id = journal::is_app_id(app_id) ? app_id : std::string{};
    // An endpoint that omits the id still gets the environment's, when one
    // is configured there. The file outranks the old HANABI_JOURNAL_* launch
    // whole, so without this a settings file written before the id existed
    // quietly sends no identity at all -- the socket and the file route
    // alike -- while the export that used to work sits right there. The
    // endpoint's own id always wins; this only fills an omission.
    if (cfg.app_id.empty())
        cfg.app_id = journal::auth_config_from_env().app_id;
    for (const auto& [value, field] :
         {std::pair{&credential_kind, &cfg.credential_kind},
          std::pair{&credential_header, &cfg.credential_header},
          std::pair{&auth_cookie, &cfg.auth_cookie},
          std::pair{&csrf_header, &cfg.csrf_header},
          std::pair{&app_id_header, &cfg.app_id_header},
          std::pair{&app_id_state_header, &cfg.app_id_state_header},
          std::pair{&error_code_header, &cfg.error_code_header},
          std::pair{&mint_path, &cfg.mint_path}})
        if (!value->empty()) *field = *value;
    cfg.wire_names = wire_names;
    cfg.wire_aliases = wire_aliases;
    cfg.wire_prefixes = wire_prefixes;
    cfg.wire_tokens = wire_tokens;
    cfg.wire_queries = wire_queries;
    cfg.link_preview_urls = link_preview_urls;
    if (!file_image_path.empty()) cfg.file_image_path = file_image_path;
    journal::resolve_web_origin(cfg, web_origin, web_verifier);
    return cfg;
}

std::string BackendEndpoint::cache_key() const {
    return "endpoint:" + id + ":" +
           (stored_type.empty() ? type : stored_type) + ":" +
           (type == "http" ? base_url : host);
}

const BackendEndpoint* BackendSettings::find(const std::string& id) const {
    for (const BackendEndpoint& e : endpoints)
        if (e.id == id) return &e;
    return nullptr;
}

const WebPanel* BackendSettings::web_panel(const std::string& id) const {
    for (const WebPanel& panel : web_panels)
        if (panel.id == id) return &panel;
    return nullptr;
}

const ChatProvider* BackendSettings::chat_provider(const std::string& id) const {
    for (const ChatProvider& provider : chat_providers)
        if (provider.id == id) return &provider;
    return nullptr;
}

std::vector<fs::path> backend_settings_candidates(
    const fs::path& cwd, const fs::path& executable_parent,
    const std::string& explicit_path) {
    if (!explicit_path.empty()) return {fs::path(explicit_path)};
    std::vector<fs::path> out;
    if (!cwd.empty()) add_candidate(out, cwd / ".settings.json");
    if (!executable_parent.empty())
        add_candidate(out, executable_parent / ".settings.json");
    if (const auto root = repo_root(cwd))
        add_candidate(out, *root / ".settings.json");
    if (const auto root = repo_root(executable_parent))
        add_candidate(out, *root / ".settings.json");
    return out;
}

BackendSettings parse_backend_settings(const std::string& text,
                                       const std::string& path) {
    BackendSettings out;
    out.present = true;
    out.path = path;
    const auto fail = [&](const std::string& what) {
        out.error = where(path, what);
        out.endpoints.clear();
        out.default_endpoint.clear();
        return out;
    };

    const json root = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded()) return fail("the file is not valid JSON");
    if (!root.is_object()) return fail("the top level must be an object");
    // Noted, not refused yet. Returning here dropped the layout file and
    // the look along with the endpoints, so one stray key from an edit
    // cost the reader their windows as well as their backend -- the very
    // thing reading those keys before the endpoints was meant to prevent.
    std::string unknownKey;
    for (const auto& [key, value] : root.items()) {
        (void)value;
        if (unknownKey.empty() && key != "default_endpoint" && key != "endpoints" &&
            key != "layout_file" && key != "stores" && key != "web_panels" &&
            key != "chat_providers" &&
            key != "theme" &&
            key != "background_kind" && key != "shader_preset" &&
            key != "text_scale" && key != "icon_theme" &&
            key != "per_thread_themes")
            unknownKey = key;
    }
    if (root.contains("layout_file")) {
        if (!root.at("layout_file").is_string())
            return fail("\"layout_file\" must be a string path, or empty");
        out.layout_file = root.at("layout_file").get<std::string>();
    }

    // Appearance (appearance_overrides.h). Read before the endpoints and
    // before the unknown-key refusal, so it survives either, and dropped
    // a key at a time rather than refusing the file: the reader gets their backend and the keys
    // that made sense, plus one sentence about the one that didn't. No
    // sentence repeats a value, here or anywhere else in this parser.
    {
        namespace look = hanabi::appearance_file;
        const auto refuse = [&](const std::string& what) {
            if (out.appearance_error.empty())
                out.appearance_error = where(path, what);
        };
        const auto choice = [&](const char* key, const char* allowed,
                                std::optional<std::string> (*read)(std::string_view),
                                std::optional<std::string>& dst) {
            if (!root.contains(key)) return;
            if (!root.at(key).is_string()) {
                refuse(std::string("\"") + key + "\" must be a string");
                return;
            }
            dst = read(root.at(key).get<std::string>());
            if (!dst)
                refuse(std::string("\"") + key +
                       "\" isn't a look this client files; it takes " + allowed);
        };
        choice("theme", "a filed preset key such as night, day, dracula, tokyo-night or win95, or system",
               look::app_theme, out.appearance.theme);
        choice("background_kind", "shader, solid, photo or off",
               look::background_kind, out.appearance.background_kind);
        choice("shader_preset",
               "a scene such as smoke, lavaLamp, northlight, fogline, beach, orbit or off",
               look::shader_preset, out.appearance.shader_preset);
        choice("icon_theme", "normal or faces", look::icon_theme,
               out.appearance.icon_theme);
        if (root.contains("text_scale")) {
            if (!root.at("text_scale").is_number())
                refuse("\"text_scale\" must be a number, where 1 is the stock size");
            else if (const double scale = root.at("text_scale").get<double>();
                     look::text_scale_in_range(scale))
                out.appearance.text_scale = scale;
            else
                refuse("\"text_scale\" must be between 0.7 and 2.0, where 1 "
                       "is the stock size and 0.9 is ninety percent");
        }
        if (root.contains("per_thread_themes")) {
            if (!root.at("per_thread_themes").is_object()) {
                refuse("\"per_thread_themes\" must be an object of thread id "
                       "to theme");
            } else {
                std::map<std::string, std::string> threads;
                for (const auto& [id, value] :
                     root.at("per_thread_themes").items()) {
                    if (id.empty() || id.size() > 512 || !value.is_string()) {
                        refuse("\"per_thread_themes\" has an entry that isn't "
                               "a thread id and a theme name; the rest still "
                               "apply");
                        continue;
                    }
                    const auto picked =
                        look::thread_theme(value.get<std::string>());
                    if (!picked) {
                        refuse("\"per_thread_themes\" names a theme this "
                               "client doesn't file; a thread takes a filed "
                               "preset key or inherit, and the rest "
                               "still apply");
                        continue;
                    }
                    threads[id] = *picked;
                }
                out.appearance.per_thread_themes = std::move(threads);
            }
        }
    }
    // Web panels, read with the appearance and for the same reason: a row
    // that doesn't make sense drops on its own, and the backend the reader
    // configured keeps working. No sentence repeats a value. An address can
    // carry a shared link's whatever-it-is, and an error is exactly the
    // text somebody pastes into a bug report.
    if (root.contains("web_panels")) {
        const auto refuse = [&](const std::string& what) {
            if (out.web_panels_error.empty())
                out.web_panels_error = where(path, what);
        };
        const json& rows = root.at("web_panels");
        if (!rows.is_array() || rows.size() > 32) {
            refuse("\"web_panels\" must be an array of at most 32 panels; "
                   "no panel is open");
        } else {
            std::set<std::string> seen;
            for (std::size_t i = 0; i < rows.size(); ++i) {
                const json& row = rows.at(i);
                const std::string at = "web_panels[" + std::to_string(i) + "]";
                const auto drop = [&](const std::string& what) {
                    refuse(at + " " + what + "; that panel isn't open, and "
                           "the rest of the file still applies");
                };
                if (!row.is_object()) { drop("must be an object"); continue; }
                bool unknown = false;
                for (const auto& [key, value] : row.items()) {
                    (void)value;
                    if (key != "id" && key != "name" && key != "url" &&
                        key != "placement" && key != "width" &&
                        key != "links")
                        unknown = true;
                }
                if (unknown) { drop("has a key this build doesn't know"); continue; }
                WebPanel panel;
                const auto text = [&](const char* key, std::string& dst) {
                    if (!row.contains(key)) return true;
                    if (!row.at(key).is_string()) return false;
                    dst = row.at(key).get<std::string>();
                    return true;
                };
                if (!text("id", panel.id) || !text("name", panel.name) ||
                    !text("url", panel.url) || !text("placement", panel.placement)) {
                    drop("has a field that isn't a string"); continue;
                }
                if (row.contains("width")) {
                    if (!row.at("width").is_number_integer()) {
                        drop("has a width that isn't a whole number of points");
                        continue;
                    }
                    panel.width = row.at("width").get<int>();
                }
                if (!endpoint_id(panel.id)) {
                    drop("needs an id of letters, digits, dots, underscores "
                         "or dashes"); continue;
                }
                if (!seen.insert(panel.id).second) {
                    drop("shares an id with a panel above it"); continue;
                }
                if (panel.name.empty() || panel.name.size() > 120) {
                    drop("needs a name to put in its header"); continue;
                }
                if (!web_panel_url(panel.url)) {
                    drop("needs an https:// address, or http:// on this Mac, "
                         "with no credentials in it"); continue;
                }
                if (panel.placement != "panel") {
                    drop("names a placement this build doesn't hold; a panel "
                         "takes \"panel\""); continue;
                }
                if (panel.width < 480 || panel.width > 1400) {
                    drop("has a width outside 480 to 1400 points"); continue;
                }
                // The panel's sidebar rows. A link takes the row's own
                // standard -- a bad one drops the panel rather than
                // quietly leaving a sidebar that's missing a page the
                // reader named -- and its path may only name a route on
                // the panel's own origin.
                if (row.contains("links")) {
                    const json& links = row.at("links");
                    if (!links.is_array() || links.size() > 32) {
                        drop("needs \"links\" to be an array of at most 32 "
                             "links");
                        continue;
                    }
                    std::set<std::string> seenLinks;
                    bool badLink = false;
                    for (std::size_t k = 0; k < links.size() && !badLink; ++k) {
                        const json& held = links.at(k);
                        const std::string whereLink =
                            at + ".links[" + std::to_string(k) + "]";
                        const auto refuseLink = [&](const std::string& what) {
                            refuse(whereLink + " " + what +
                                   "; that panel isn't open, and the rest "
                                   "of the file still applies");
                            badLink = true;
                        };
                        if (!held.is_object()) {
                            refuseLink("must be an object");
                            break;
                        }
                        bool unknownLinkKey = false;
                        for (const auto& [key, value] : held.items()) {
                            (void)value;
                            if (key != "id" && key != "name" && key != "path")
                                unknownLinkKey = true;
                        }
                        if (unknownLinkKey) {
                            refuseLink("has a key this build doesn't know");
                            break;
                        }
                        WebPanelLink link;
                        const auto linkText = [&](const char* key,
                                                  std::string& dst) {
                            if (!held.contains(key) || !held.at(key).is_string())
                                return false;
                            dst = held.at(key).get<std::string>();
                            return true;
                        };
                        if (!linkText("id", link.id) ||
                            !linkText("name", link.name) ||
                            !linkText("path", link.path)) {
                            refuseLink("needs an id, a name and a path, each "
                                       "a string");
                            break;
                        }
                        if (!endpoint_id(link.id)) {
                            refuseLink("needs an id of letters, digits, dots, "
                                       "underscores or dashes");
                            break;
                        }
                        if (!seenLinks.insert(link.id).second) {
                            refuseLink("shares an id with a link above it");
                            break;
                        }
                        if (link.name.empty() || link.name.size() > 120) {
                            refuseLink("needs a name to put in the sidebar");
                            break;
                        }
                        if (!hanabi::web_panel::valid_path(link.path)) {
                            refuseLink("needs a path that starts with one "
                                       "slash and stays on the panel's own "
                                       "address, with no query or fragment");
                            break;
                        }
                        panel.links.push_back(std::move(link));
                    }
                    if (badLink) continue;
                }
                out.web_panels.push_back(std::move(panel));
            }
        }
    }
    // Chat providers, read beside the web panels and under the same
    // policy: a row that doesn't make sense drops on its own, the first
    // refusal is the one said out loud, and no sentence repeats a value.
    // That last part matters most here, because this is the block that
    // can hold a key.
    if (root.contains("chat_providers")) {
        const auto refuse = [&](const std::string& what) {
            if (out.chat_providers_error.empty())
                out.chat_providers_error = where(path, what);
        };
        const json& rows = root.at("chat_providers");
        if (!rows.is_array() || rows.size() > 32) {
            refuse("\"chat_providers\" must be an array of at most 32 "
                   "providers; no provider is open");
        } else {
            // A model id as servers spell them: one token, which may hold
            // slashes and colons. Whitespace or a control character means
            // somebody pasted a sentence, not an id.
            const auto model_id = [](const std::string& v) {
                if (v.empty() || v.size() > 256) return false;
                return std::all_of(v.begin(), v.end(), [](unsigned char c) {
                    return c > ' ' && c != 0x7f;
                });
            };
            const auto env_name = [](const std::string& v) {
                if (v.empty() || v.size() > 128) return false;
                const unsigned char first = static_cast<unsigned char>(v.front());
                if (std::isalpha(first) == 0 && first != '_') return false;
                return std::all_of(v.begin(), v.end(), [](unsigned char c) {
                    return std::isalnum(c) != 0 || c == '_';
                });
            };
            std::set<std::string> seen;
            for (std::size_t i = 0; i < rows.size(); ++i) {
                const json& row = rows.at(i);
                const std::string at = "chat_providers[" + std::to_string(i) + "]";
                const auto drop = [&](const std::string& what) {
                    refuse(at + " " + what + "; that provider isn't open, "
                           "and the rest of the file still applies");
                };
                if (!row.is_object()) { drop("must be an object"); continue; }
                bool unknown = false;
                for (const auto& [key, value] : row.items()) {
                    (void)value;
                    if (key != "id" && key != "name" && key != "kind" &&
                        key != "base_url" && key != "api_key" &&
                        key != "api_key_env" && key != "model" &&
                        key != "models" && key != "send_chat_id")
                        unknown = true;
                }
                if (unknown) { drop("has a key this build doesn't know"); continue; }
                ChatProvider provider;
                const auto text = [&](const char* key, std::string& dst) {
                    if (!row.contains(key)) return true;
                    if (!row.at(key).is_string()) return false;
                    dst = row.at(key).get<std::string>();
                    return true;
                };
                if (!text("id", provider.id) || !text("name", provider.name) ||
                    !text("kind", provider.kind) ||
                    !text("base_url", provider.base_url) ||
                    !text("api_key", provider.api_key) ||
                    !text("api_key_env", provider.api_key_env) ||
                    !text("model", provider.model)) {
                    drop("has a field that isn't a string"); continue;
                }
                if (!endpoint_id(provider.id)) {
                    drop("needs an id of letters, digits, dots, underscores "
                         "or dashes"); continue;
                }
                if (!seen.insert(provider.id).second) {
                    drop("shares an id with a provider above it"); continue;
                }
                if (provider.name.empty() || provider.name.size() > 120) {
                    drop("needs a name to put in the sidebar"); continue;
                }
                if (provider.kind != "openai_compat") {
                    drop("names a kind this build doesn't speak; a provider "
                         "takes \"openai_compat\""); continue;
                }
                // The panel rule, plus a root's own: a query or a fragment
                // has nothing to say about an API root, and a key pasted
                // into one would ride every request and every log line a
                // path reaches.
                if (!web_panel_url(provider.base_url,
                                   /*allow_tailscale=*/true) ||
                    provider.base_url.find_first_of("?#") != std::string::npos) {
                    drop("needs \"base_url\" to be an https:// address, or "
                         "http:// on this Mac or on your Tailscale network "
                         "(a *.ts.net name, or 100.64.0.0/10), with no "
                         "credentials, query or fragment in it"); continue;
                }
                if (row.contains("api_key") && row.contains("api_key_env")) {
                    drop("names a key twice; keep \"api_key\" or "
                         "\"api_key_env\", not both"); continue;
                }
                if (!provider.api_key_env.empty() &&
                    !env_name(provider.api_key_env)) {
                    drop("needs \"api_key_env\" to name an environment "
                         "variable"); continue;
                }
                if (row.contains("models")) {
                    const json& models = row.at("models");
                    if (!models.is_array() || models.empty() ||
                        models.size() > 128) {
                        drop("needs \"models\" to be an array of 1 to 128 "
                             "models"); continue;
                    }
                    std::set<std::string> seenModels;
                    bool bad = false;
                    for (const json& m : models) {
                        if (!m.is_string() || !model_id(m.get<std::string>()) ||
                            !seenModels.insert(m.get<std::string>()).second)
                            bad = true;
                        else
                            provider.models.push_back(m.get<std::string>());
                    }
                    if (bad) {
                        drop("has a model that isn't one model id, or names "
                             "one twice"); continue;
                    }
                }
                if (!provider.model.empty() && !model_id(provider.model)) {
                    drop("needs \"model\" to be one model id"); continue;
                }
                if (provider.model.empty() && provider.models.empty()) {
                    drop("needs a \"model\", or \"models\" to take the "
                         "first from"); continue;
                }
                if (row.contains("send_chat_id")) {
                    if (!row.at("send_chat_id").is_boolean()) {
                        drop("needs \"send_chat_id\" to be true or false");
                        continue;
                    }
                    provider.send_chat_id = row.at("send_chat_id").get<bool>();
                    // The id exists for a bridge on this Mac. A hosted
                    // server gets the history and the key, and nothing
                    // about how Hanabi files the chat locally.
                    if (provider.send_chat_id && !loopback_url(provider.base_url)) {
                        drop("can only set \"send_chat_id\" for a server "
                             "on this Mac"); continue;
                    }
                }
                out.chat_providers.push_back(std::move(provider));
            }
        }
    }
    if (!unknownKey.empty())
        return fail("unknown top-level key \"" + unknownKey + "\"");
    // Plugin stores. A bad row refuses the file the way a bad endpoint does,
    // because quietly dropping it would look exactly like a store that went
    // down. Nothing here repeats a value: one of these fields is a token.
    if (root.contains("stores")) {
        if (!root.at("stores").is_array() || root.at("stores").size() > 32)
            return fail("\"stores\" must be an array of at most 32 stores");
        std::set<std::string> seenStores;
        for (std::size_t i = 0; i < root.at("stores").size(); ++i) {
            const json& row = root.at("stores").at(i);
            const std::string at = "stores[" + std::to_string(i) + "]";
            if (!row.is_object()) return fail(at + " must be an object");
            for (const auto& [key, value] : row.items()) {
                (void)value;
                if (key != "url" && key != "token")
                    return fail(at + " has unknown key \"" + key + "\"");
            }
            if (!row.contains("url") || !row.at("url").is_string())
                return fail(at + ".\"url\" must be a string");
            StoreEndpoint store;
            const auto canonical = api::store::canonical_store_url(row.at("url").get<std::string>());
            if (!canonical)
                return fail(at + ".\"url\" must be an https:// base URL, or http:// "
                                 "on this Mac, with no query or credentials in it");
            store.url = *canonical;
            if (row.contains("token")) {
                if (!row.at("token").is_string())
                    return fail(at + ".\"token\" must be a string");
                store.token = row.at("token").get<std::string>();
            }
            if (!seenStores.insert(store.url).second)
                return fail("two stores share one URL");
            out.stores.push_back(std::move(store));
        }
    }
    // No endpoints at all is a file somebody wrote for the layout, the look
    // or a web panel or a chat provider. It doesn't describe a backend, so it doesn't replace
    // one either: the mock and the environment stay where they were, which
    // is what lets a fresh clone gain a panel without losing its sample
    // data. Naming a default for endpoints that aren't there is still a
    // mistake worth saying out loud.
    if (!root.contains("endpoints")) {
        if (root.contains("default_endpoint"))
            return fail("\"default_endpoint\" names an endpoint, but the "
                        "file doesn't describe any");
        return out;
    }
    if (!root.at("endpoints").is_array())
        return fail("\"endpoints\" must be an array");
    if (root.at("endpoints").empty())
        return fail("\"endpoints\" is empty; name at least one endpoint, or "
                    "remove the file to use Mock and the environment");
    if (root.contains("default_endpoint")) {
        if (!root.at("default_endpoint").is_string())
            return fail("\"default_endpoint\" must be a string");
        out.default_endpoint = root.at("default_endpoint").get<std::string>();
    }

    static const std::set<std::string> kCommon = {
        "id", "name", "type", "web_base_url"};
    static const std::set<std::string> kSocket = {
        "host", "mint_host", "verifier", "app_id", "proxy_host",
        "proxy_port", "validity_secs", "web_origin", "web_verifier",
        "credential_kind", "credential_header", "auth_cookie",
        "csrf_header", "app_id_header", "app_id_state_header",
        "error_code_header", "mint_path", "wire_names", "wire_aliases",
        "wire_prefixes", "wire_tokens", "wire_queries",
        "link_preview_urls", "file_image_path"};
    static const std::set<std::string> kHttp = {"base_url", "token"};

    std::set<std::string> seen;
    for (std::size_t i = 0; i < root.at("endpoints").size(); ++i) {
        const json& row = root.at("endpoints").at(i);
        const std::string at = "endpoints[" + std::to_string(i) + "]";
        if (!row.is_object()) return fail(at + " must be an object");

        BackendEndpoint e;
        const auto string_field = [&](const char* key, std::string& dst,
                                      bool required) -> std::string {
            if (!row.contains(key))
                return required ? at + " is missing \"" + key + "\""
                                : std::string{};
            if (!row.at(key).is_string())
                return at + ".\"" + key + "\" must be a string";
            dst = row.at(key).get<std::string>();
            if (required && dst.empty())
                return at + ".\"" + key + "\" must not be empty";
            return {};
        };
        const auto int_field = [&](const char* key, int& dst, int lo,
                                   int hi) -> std::string {
            if (!row.contains(key)) return {};
            if (!row.at(key).is_number_integer())
                return at + ".\"" + key + "\" must be a whole number";
            const long long n = row.at(key).get<long long>();
            if (n < lo || n > hi)
                return at + ".\"" + key + "\" must be between " +
                       std::to_string(lo) + " and " + std::to_string(hi);
            dst = static_cast<int>(n);
            return {};
        };

        if (const std::string bad = string_field("id", e.id, true); !bad.empty())
            return fail(bad);
        if (!endpoint_id(e.id))
            return fail(at + ".\"id\" may use letters, digits, dot, dash and "
                             "underscore, up to 64 characters");
        if (e.id == kMockEndpointId || e.id == kEnvironmentEndpointId ||
            e.id == "default")
            return fail(at + ".\"id\" is reserved; choose another id");
        if (!seen.insert(e.id).second)
            return fail("two endpoints share the id \"" + e.id + "\"");
        if (const std::string bad = string_field("name", e.name, true);
            !bad.empty())
            return fail(bad);
        if (e.name.size() > 80)
            return fail(at + ".\"name\" is longer than 80 characters");
        e.type.clear();
        if (const std::string bad = string_field("type", e.type, false);
            !bad.empty())
            return fail(bad);
        // Older files used other spellings for the same two transports.
        // The fields settle it without keeping those names in the program:
        // a host with the journal credential fields is a journal endpoint,
        // and a base URL is HTTP. A recognized type still wins, so a
        // genuinely mixed row gets the wrong-type key refusal below.
        if (e.type != "journal" && e.type != "http") {
            e.stored_type = e.type;
            const bool journal_shape = row.contains("host") &&
                                       row.contains("mint_host") &&
                                       row.contains("verifier");
            const bool http_shape = row.contains("base_url");
            if (journal_shape && !http_shape)
                e.type = "journal";
            else if (http_shape && !journal_shape)
                e.type = "http";
            else
                return fail(at +
                            " doesn't describe a usable endpoint; set "
                            "\"type\" to \"journal\" with \"host\", "
                            "\"mint_host\" and \"verifier\", or to "
                            "\"http\" with \"base_url\"");
        }
        if (const std::string bad =
                string_field("web_base_url", e.web_base_url, false);
            !bad.empty())
            return fail(bad);
        if (!e.web_base_url.empty() && !http_url(e.web_base_url))
            return fail(at + ".\"web_base_url\" must be an http:// or "
                             "https:// URL, or empty");

        for (const auto& [key, value] : row.items()) {
            (void)value;
            const std::set<std::string>& own =
                e.type == "http" ? kHttp : kSocket;
            if (kCommon.count(key) == 0 && own.count(key) == 0)
                return fail(at + " has unknown or wrong-type key \"" + key +
                            "\" for a " + e.type + " endpoint");
        }

        if (e.type == "http") {
            if (const std::string bad = string_field("base_url", e.base_url, true);
                !bad.empty())
                return fail(bad);
            if (const std::string bad = string_field("token", e.token, false);
                !bad.empty())
                return fail(bad);
            if (!http_url(e.base_url))
                return fail(at + ".\"base_url\" must be an http:// or "
                                 "https:// URL");
        } else {
            for (const auto& [key, dst, required] :
                 {std::tuple{"host", &e.host, true},
                  std::tuple{"mint_host", &e.mint_host, true},
                  std::tuple{"verifier", &e.verifier, true},
                  std::tuple{"app_id", &e.app_id, false},
                  std::tuple{"proxy_host", &e.proxy_host, false},
                  std::tuple{"web_origin", &e.web_origin, false},
                  std::tuple{"web_verifier", &e.web_verifier, false},
                  std::tuple{"credential_kind", &e.credential_kind, false},
                  std::tuple{"credential_header", &e.credential_header, false},
                  std::tuple{"auth_cookie", &e.auth_cookie, false},
                  std::tuple{"csrf_header", &e.csrf_header, false},
                  std::tuple{"app_id_header", &e.app_id_header, false},
                  std::tuple{"app_id_state_header", &e.app_id_state_header, false},
                  std::tuple{"error_code_header", &e.error_code_header, false},
                  std::tuple{"mint_path", &e.mint_path, false}}) {
                if (const std::string bad = string_field(key, *dst, required);
                    !bad.empty())
                    return fail(bad);
            }
            if (const std::string bad =
                    int_field("proxy_port", e.proxy_port, 1, 65535);
                !bad.empty())
                return fail(bad);
            if (const std::string bad =
                    int_field("validity_secs", e.validity_secs, 1, 2147483647);
                !bad.empty())
                return fail(bad);
            if (!bare_host(e.host))
                return fail(at + ".\"host\" must be a bare host[:port], with "
                                 "no scheme or path");
            if (!bare_host(e.mint_host))
                return fail(at + ".\"mint_host\" must be a bare host[:port], "
                                 "with no scheme or path");
            if (!bare_host(e.proxy_host, /*port_allowed=*/false))
                return fail(at + ".\"proxy_host\" must be a bare host; its "
                                 "port is \"proxy_port\"");
            if (!e.web_origin.empty() && !bare_host(e.web_origin))
                return fail(at + ".\"web_origin\" must be a bare host[:port], "
                                 "or empty");
            if (has_space(e.verifier))
                return fail(at + ".\"verifier\" must not contain spaces");
            if (!e.app_id.empty() && !journal::is_app_id(e.app_id))
                return fail(at + ".\"app_id\" must be digits only, at most 20, "
                                 "as a string");
            if (e.web_origin.empty() != e.web_verifier.empty())
                return fail(at + " needs \"web_origin\" and \"web_verifier\" "
                                 "together, or neither");
            if (has_space(e.web_verifier))
                return fail(at + ".\"web_verifier\" must not contain spaces");
            for (const auto& [key, value] :
                 {std::pair{"credential_kind", &e.credential_kind},
                  std::pair{"credential_header", &e.credential_header},
                  std::pair{"auth_cookie", &e.auth_cookie},
                  std::pair{"csrf_header", &e.csrf_header},
                  std::pair{"app_id_header", &e.app_id_header},
                  std::pair{"app_id_state_header", &e.app_id_state_header},
                  std::pair{"error_code_header", &e.error_code_header}})
                if (!value->empty() && !journal::is_wire_name(*value))
                    return fail(at + ".\"" + key +
                                "\" may use letters, digits, dot, dash and "
                                "underscore, or be empty for the default");
            if (!e.mint_path.empty() && !journal::is_mint_path(e.mint_path))
                return fail(at + ".\"mint_path\" must be an absolute path "
                                 "carrying {verifier} and {validity}, or empty "
                                 "for the default");
            for (const auto& [key, dst] :
                 {std::pair{"wire_names", &e.wire_names},
                  std::pair{"wire_aliases", &e.wire_aliases},
                  std::pair{"wire_prefixes", &e.wire_prefixes},
                  std::pair{"wire_tokens", &e.wire_tokens},
                  std::pair{"wire_queries", &e.wire_queries},
                  std::pair{"link_preview_urls", &e.link_preview_urls}}) {
                if (!row.contains(key)) continue;
                if (!row.at(key).is_object())
                    return fail(at + ".\"" + key +
                                "\" must be an object of Hanabi's name to "
                                "your server's spelling");
                for (const auto& [name, value] : row.at(key).items()) {
                    if (name.empty() || name.size() > 128 || !value.is_string() ||
                        value.get<std::string>().empty() ||
                        value.get<std::string>().size() > 8192)
                        return fail(at + ".\"" + key +
                                    "\" has an entry that isn't a name and a "
                                    "non-empty string");
                    (*dst)[name] = value.get<std::string>();
                }
            }
            if (const std::string bad =
                    string_field("file_image_path", e.file_image_path, false);
                !bad.empty())
                return fail(bad);
            if (!e.file_image_path.empty() &&
                (e.file_image_path.front() != '/' || has_space(e.file_image_path)))
                return fail(at + ".\"file_image_path\" must be an absolute "
                                 "path on the web companion, or empty");
        }
        out.endpoints.push_back(std::move(e));
    }

    if (out.default_endpoint.empty())
        out.default_endpoint = out.endpoints.front().id;
    if (out.default_endpoint != kMockEndpointId &&
        out.find(out.default_endpoint) == nullptr)
        return fail("\"default_endpoint\" names no endpoint in the file "
                    "(Mock is \"mock\")");
    return out;
}

BackendSettings load_backend_settings(const fs::path& cwd,
                                      const fs::path& executable_parent,
                                      const std::string& explicit_path) {
    for (const fs::path& path :
         backend_settings_candidates(cwd, executable_parent, explicit_path)) {
        std::error_code ec;
        if (!fs::is_regular_file(path, ec)) continue;
        std::ifstream in(path);
        if (!in) {
            BackendSettings out;
            out.present = true;
            out.path = path.string();
            out.error = where(out.path, "the file exists but cannot be read");
            return out;
        }
        std::ostringstream body;
        body << in.rdbuf();
        return parse_backend_settings(body.str(), path.string());
    }
    return {};
}

BackendSettings load_backend_settings() {
    std::error_code ec;
    const char* explicit_path = std::getenv("HANABI_SETTINGS_JSON");
    return load_backend_settings(fs::current_path(ec), executable_parent(),
                                 explicit_path != nullptr ? explicit_path : "");
}

EndpointSelection select_backend_endpoint(const BackendSettings& settings,
                                          const std::string& remembered,
                                          const std::string& override_id) {
    const auto usable = [&](const std::string& id) {
        return id == kMockEndpointId || settings.find(id) != nullptr;
    };
    if (!override_id.empty()) {
        const std::string id =
            override_id == "default" ? settings.default_endpoint : override_id;
        if (!usable(id))
            return {{},
                    "HANABI_BACKEND_ENDPOINT names no endpoint in "
                    ".settings.json (Mock is \"mock\", the file's choice is "
                    "\"default\")"};
        return {id, {}};
    }
    if (usable(remembered)) return {remembered, {}};
    if (usable(settings.default_endpoint)) return {settings.default_endpoint, {}};
    return {kMockEndpointId, {}};
}

std::optional<BackendEndpoint> environment_endpoint(const Config& cfg) {
    const journal::AuthConfig auth = journal::auth_config_from_env();
    // The backend the environment actually asked for wins when both are
    // described; otherwise a configured socket is worth offering even in a
    // launch that started on Mock.
    if (cfg.backend != "http" && auth.configured()) {
        BackendEndpoint e;
        e.id = kEnvironmentEndpointId;
        e.name = "Environment";
        e.type = "journal";
        e.host = auth.host;
        e.mint_host = auth.mint_host;
        e.verifier = auth.verifier;
        e.app_id = auth.app_id;
        e.proxy_host = auth.proxy_host;
        e.proxy_port = auth.proxy_port;
        e.validity_secs = auth.validity_secs;
        e.web_origin = auth.web_origin;
        e.web_verifier = auth.web_verifier;
        e.credential_kind = auth.credential_kind;
        e.credential_header = auth.credential_header;
        e.auth_cookie = auth.auth_cookie;
        e.csrf_header = auth.csrf_header;
        e.app_id_header = auth.app_id_header;
        e.app_id_state_header = auth.app_id_state_header;
        e.error_code_header = auth.error_code_header;
        e.mint_path = auth.mint_path;
        e.wire_names = auth.wire_names; e.wire_aliases = auth.wire_aliases;
        e.wire_prefixes = auth.wire_prefixes; e.wire_tokens = auth.wire_tokens; e.wire_queries = auth.wire_queries;
        e.link_preview_urls = auth.link_preview_urls; e.file_image_path = auth.file_image_path;
        e.web_base_url = cfg.web_base_url;
        return e;
    }
    if (cfg.http_ready()) {
        BackendEndpoint e;
        e.id = kEnvironmentEndpointId;
        e.name = "Environment";
        e.type = "http";
        e.base_url = cfg.base_url;
        e.token = cfg.token;
        e.web_base_url = cfg.web_base_url;
        return e;
    }
    return std::nullopt;
}

}  // namespace api
