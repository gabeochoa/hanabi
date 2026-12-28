#include "butterfly_client.h"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <thread>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include "../../vendor/nlohmann/json.hpp"
#include "http_client.h"

namespace api::butterfly {
namespace fs = std::filesystem;
namespace {

using json = nlohmann::json;

// Where the bundled helper listens, and where the launch scripts put a
// Butterfly nobody moved. The daemon's own default is the same address;
// this copy exists because the auto-start has to ask before it spawns.
constexpr const char* kBundledUrl = "http://127.0.0.1:18620";
constexpr const char* kBundledListen = "127.0.0.1:18620";

State& held() {
    static State state;
    return state;
}

std::string environment(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? value : "";
}

void say(std::string* error, std::string what) {
    if (error != nullptr) *error = std::move(what);
}

// A Butterfly address somebody typed, cleaned to the origin (plus any
// path prefix) the requests hang off. Nothing is echoed back on a
// refusal: an address can carry a credential, and an error is exactly
// the text a reader pastes into a bug report.
std::optional<std::string> clean_url(std::string url, std::string* error) {
    const auto refuse = [&] {
        say(error,
            "HANABI_BUTTERFLY_URL needs to be an http:// or https:// "
            "address with no credentials, query or fragment in it, such "
            "as http://127.0.0.1:18620.");
        return std::nullopt;
    };
    for (const unsigned char c : url)
        if (c <= ' ' || c == '\\' || c == '"' || c == '<' || c == '>')
            return refuse();
    const std::size_t scheme_end = url.find("://");
    if (scheme_end == std::string::npos) return refuse();
    const std::string scheme = url.substr(0, scheme_end);
    if (scheme != "http" && scheme != "https") return refuse();
    const std::size_t host_start = scheme_end + 3;
    if (host_start >= url.size() ||
        url.find_first_of("?#", host_start) != std::string::npos)
        return refuse();
    const std::size_t path_start = url.find('/', host_start);
    const std::string authority = url.substr(
        host_start, (path_start == std::string::npos ? url.size()
                                                     : path_start) -
                        host_start);
    if (authority.empty() || authority.find('@') != std::string::npos)
        return refuse();
    while (url.size() > host_start && url.back() == '/') url.pop_back();
    if (url.size() <= host_start) return refuse();
    return url;
}

// The host of a url that already passed a shape check, lowercased, with
// any port off it.
std::string host_of(const std::string& url) {
    const std::size_t start = url.find("://");
    if (start == std::string::npos) return {};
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
    for (char& c : host) c = static_cast<char>(std::tolower((unsigned char)c));
    return host;
}

// This Mac, in the spellings a discovery document uses. A hostname that
// merely starts with the loopback digits isn't this Mac, so the digits
// have to be a whole address.
bool loopback(const std::string& url) {
    const std::string host = host_of(url);
    if (host == "localhost" || host == "[::1]") return true;
    std::size_t from = 0;
    for (int part = 0; part < 4; ++part) {
        const std::size_t dot = host.find('.', from);
        if ((part < 3) != (dot != std::string::npos)) return false;
        const std::string piece = host.substr(
            from, (dot == std::string::npos ? host.size() : dot) - from);
        if (piece.empty() || piece.size() > 3 ||
            !std::all_of(piece.begin(), piece.end(),
                         [](unsigned char c) { return std::isdigit(c) != 0; }) ||
            (part == 0 && piece != "127"))
            return false;
        from = dot + 1;
    }
    return true;
}

// One plain sentence out of a Butterfly error body, capped, with the
// shapes keys take cut out of it. Butterfly promises not to echo a key;
// a sentence worth showing doesn't need the client to take that on
// trust, because a provider somebody just pasted may carry one.
std::string sentence(const std::string& body) {
    const json root = json::parse(body, nullptr, /*allow_exceptions=*/false);
    std::string out;
    if (root.is_object()) {
        for (const char* key : {"error", "detail", "message"}) {
            if (!root.contains(key)) continue;
            const json& held_value = root.at(key);
            if (held_value.is_string()) {
                out = held_value.get<std::string>();
                break;
            }
            if (held_value.is_object() && held_value.contains("message") &&
                held_value.at("message").is_string()) {
                out = held_value.at("message").get<std::string>();
                break;
            }
        }
    }
    std::string flat;
    bool space = true;
    for (const unsigned char c : out) {
        if (c <= ' ' || c == 0x7f) {
            space = true;
            continue;
        }
        if (space && !flat.empty()) flat.push_back(' ');
        space = false;
        flat.push_back(static_cast<char>(c));
    }
    for (const char* mark : {"Bearer ", "bearer ", "sk-"}) {
        std::size_t at = 0;
        const std::string wanted = mark;
        while ((at = flat.find(wanted, at)) != std::string::npos) {
            std::size_t end = at + wanted.size();
            while (end < flat.size() &&
                   (std::isalnum(static_cast<unsigned char>(flat[end])) != 0 ||
                    flat[end] == '-' || flat[end] == '_' || flat[end] == '.'))
                ++end;
            if (end == at + wanted.size()) break;
            flat.replace(at, end - at, "[key]");
            at += 5;
        }
    }
    if (flat.size() > 320) flat.resize(320);
    return flat;
}

// What went wrong, in words that say what to do next. Transport weather
// and a refused token are different mornings, so they don't share a
// sentence.
std::string failure(const std::string& url, const HttpAnswer& answer) {
    if (answer.status == 401 || answer.status == 403)
        return "Butterfly at " + url + " refused this client's token (HTTP " +
               std::to_string(answer.status) +
               "). Check HANABI_BUTTERFLY_TOKEN.";
    if (answer.status != 0) {
        const std::string said = sentence(answer.body);
        return "Butterfly at " + url + " answered HTTP " +
               std::to_string(answer.status) +
               (said.empty() ? "." : ": " + said);
    }
    if (answer.error.rfind("an https address", 0) == 0) return answer.error;
    return "Butterfly didn't answer at " + url +
           ". Check that it's running there, or unset "
           "HANABI_BUTTERFLY_URL to run without it.";
}

HttpAnswer ask(const std::string& url, const std::string& method,
               const std::string& path, const std::string& body = {},
               int read_timeout_secs = 5) {
    return http_request(method, url, path,
                        environment("HANABI_BUTTERFLY_TOKEN"), body,
                        read_timeout_secs);
}

// Where a POST goes, or the plain reason there isn't anywhere. The url
// is copied out before the request, which is what lets a probe run off
// the UI thread without holding a reference into state().
std::optional<std::string> posted_url(std::string* error) {
    const std::string url = held().url;
    if (url.empty()) {
        say(error,
            "Hanabi isn't configured with a Butterfly, so there's "
            "nothing to save a service to.");
        return std::nullopt;
    }
    return url;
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

bool healthy(const std::string& url) {
    const HttpAnswer answer = ask(url, "GET", "/api/butterfly/health", {}, 2);
    if (!answer.ok) return false;
    const json root =
        json::parse(answer.body, nullptr, /*allow_exceptions=*/false);
    // Something else holding the port shouldn't be adopted as the
    // reader's services, so the answer has to name itself the way
    // Butterfly's health does.
    return root.is_object() && root.value("ok", false) &&
           root.contains("version");
}

// Start the bundled helper detached, with its output kept where a reader
// with a problem can find it. The double fork is what keeps a helper
// that dies from sitting as a zombie of an app that runs all day.
bool spawn_helper(const fs::path& helper, const fs::path& settings) {
    const fs::path home = environment("HOME");
    fs::path log = "/dev/null";
    if (!home.empty()) {
        std::error_code ec;
        const fs::path dir = home / ".local/state/hanabi";
        fs::create_directories(dir, ec);
        if (!ec) log = dir / "butterfly.log";
    }
    const std::string helper_text = helper.string();
    const std::string settings_text = settings.string();
    const std::string log_text = log.string();
    const pid_t first = fork();
    if (first < 0) return false;
    if (first > 0) {
        int status = 0;
        while (waitpid(first, &status, 0) < 0) {
        }
        return true;  // health, not this, says whether it came up
    }
    if (fork() != 0) _exit(0);
    setsid();
    const int out = open(log_text.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    const int in = open("/dev/null", O_RDONLY);
    if (in >= 0) dup2(in, STDIN_FILENO);
    if (out >= 0) {
        dup2(out, STDOUT_FILENO);
        dup2(out, STDERR_FILENO);
    }
    if (settings_text.empty())
        execl(helper_text.c_str(), helper_text.c_str(), "--listen",
              kBundledListen, static_cast<char*>(nullptr));
    else
        execl(helper_text.c_str(), helper_text.c_str(), "--listen",
              kBundledListen, "--settings", settings_text.c_str(),
              static_cast<char*>(nullptr));
    _exit(127);
}

// The helper beside a bundle's executable, when there is one. output/
// never holds a Helpers directory, so a gate, a capture and a dev run
// can't reach this even by accident -- which is the point, since those
// launches have to stay exactly as hermetic as they were.
std::optional<std::string> bundled_url() {
    const fs::path parent = executable_parent();
    if (parent.empty()) return std::nullopt;
    const fs::path helper = parent / "../Helpers/butterfly";
    std::error_code ec;
    if (!fs::is_regular_file(helper, ec) ||
        access(helper.c_str(), X_OK) != 0)
        return std::nullopt;
    if (healthy(kBundledUrl)) return std::string(kBundledUrl);
    // The legacy file the ordinary loader would have read, named outright
    // because a helper started from a bundle inherits a working directory
    // that says nothing about where the reader keeps their configuration.
    fs::path settings;
    for (const fs::path& candidate : backend_settings_candidates(
             fs::current_path(ec), parent,
             environment("HANABI_SETTINGS_JSON"))) {
        if (fs::is_regular_file(candidate, ec)) {
            settings = candidate;
            break;
        }
    }
    if (!spawn_helper(helper, settings)) return std::nullopt;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        if (healthy(kBundledUrl)) return std::string(kBundledUrl);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return std::nullopt;
}

}  // namespace

const State& state() { return held(); }

std::optional<BackendSettings> parse_discovery(const std::string& text,
                                               const std::string& url,
                                               std::string* error) {
    json root = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (!root.is_object()) {
        say(error, "Butterfly at " + url +
                       " answered with something that isn't a discovery "
                       "document.");
        return std::nullopt;
    }

    // Butterfly's own metadata comes out first. The settings parser
    // refuses a top-level key it doesn't know -- the right rule for a
    // file somebody typed, where a stray key is a typo worth naming --
    // so discovery is where the extra key stops.
    State next;
    next.connected = true;
    next.url = url;
    std::string legacy_detail;
    if (root.contains("butterfly") && root.at("butterfly").is_object()) {
        const json& meta = root.at("butterfly");
        const auto text_of = [](const json& row, const char* key) {
            return row.contains(key) && row.at(key).is_string()
                       ? row.at(key).get<std::string>()
                       : std::string{};
        };
        next.name = text_of(meta, "name");
        next.providers_dir = text_of(meta, "providers_dir");
        legacy_detail = text_of(meta, "detail");
        if (meta.contains("providers") && meta.at("providers").is_array())
            for (const json& row : meta.at("providers")) {
                if (!row.is_object()) continue;
                ServiceInfo service;
                service.id = text_of(row, "id");
                service.name = text_of(row, "name");
                service.kind = text_of(row, "kind");
                service.source = text_of(row, "source");
                service.detail = text_of(row, "detail");
                service.ok = row.value("ok", false);
                if (!service.id.empty() || !service.name.empty())
                    next.services.push_back(std::move(service));
            }
        const auto number_of = [](const json& row, const char* key, long long fallback) {
            return row.contains(key) && row.at(key).is_number_integer()
                       ? row.at(key).get<long long>() : fallback;
        };
        next.version = static_cast<int>(number_of(meta, "version", -1));
        if (meta.contains("process") && meta.at("process").is_object()) {
            next.pid = number_of(meta.at("process"), "pid", 0);
            next.uptime_seconds = number_of(meta.at("process"), "uptime_seconds", 0);
        }
        if (meta.contains("machines") && meta.at("machines").is_array())
            for (const json& row : meta.at("machines")) {
                if (!row.is_object()) continue;
                MachineInfo m;
                m.id = text_of(row, "id"); m.name = text_of(row, "name");
                m.reported_name = text_of(row, "reported_name");
                m.icon = text_of(row, "icon"); m.kind = text_of(row, "kind");
                m.platform = text_of(row, "platform");
                m.state = text_of(row, "state"); m.phase = text_of(row, "phase");
                m.detail = text_of(row, "detail"); m.trace_id = text_of(row, "trace_id");
                m.this_machine = row.value("this_machine", false);
                m.ok = row.value("ok", false);
                m.version = static_cast<int>(number_of(row, "version", -1));
                m.latency_ms = static_cast<int>(number_of(row, "latency_ms", 0));
                m.services = static_cast<int>(number_of(row, "services", 0));
                m.checked_at = number_of(row, "checked_at", 0);
                if (!m.name.empty()) next.machines.push_back(std::move(m));
            }
        if (meta.contains("traces") && meta.at("traces").is_array())
            for (const json& row : meta.at("traces")) {
                if (!row.is_object()) continue;
                TraceInfo t{text_of(row, "trace_id"), text_of(row, "method"),
                            text_of(row, "path"), number_of(row, "at", 0)};
                if (!t.trace_id.empty()) next.traces.push_back(std::move(t));
            }
    }
    root.erase("butterfly");

    // A machine-generated document says "nothing here" with nulls and
    // empty lists where a hand-written file leaves the key out. Both
    // mean the same thing, and the parser only takes the second
    // spelling, so the translation belongs on this side of it.
    for (auto it = root.begin(); it != root.end();)
        it = it.value().is_null() ? root.erase(it) : std::next(it);
    bool bad_appearance = false;
    if (root.contains("appearance")) {
        // The local file spells the look in flat keys. A document that
        // groups them still carries the reader's theme, so the group is
        // opened out rather than refused; a flat key already present
        // wins, because it's the spelling the parser was written for.
        if (root.at("appearance").is_object()) {
            for (const auto& [key, value] : root.at("appearance").items())
                if (!root.contains(key)) root[key] = value;
        } else {
            bad_appearance = true;
        }
        root.erase("appearance");
    }
    if (root.contains("endpoints") && root.at("endpoints").is_array() &&
        root.at("endpoints").empty())
        root.erase("endpoints");
    if (!root.contains("endpoints")) root.erase("default_endpoint");
    if (root.contains("chat_providers") &&
        root.at("chat_providers").is_array()) {
        for (json& row : root.at("chat_providers")) {
            if (!row.is_object()) continue;
            // Keys stay in Butterfly. It promises not to send one, and
            // the client not holding one shouldn't rest on a promise.
            row.erase("api_key");
            row.erase("api_key_env");
            row.erase("api_key_file");
            // The one bearer a discovery row may carry is Butterfly's
            // own. A token-protected daemon guards chat traffic too,
            // and without this every completion would answer 401 while
            // discovery looked healthy. The row names the environment
            // variable, never the value, and service keys still never
            // leave the daemon.
            if (!environment("HANABI_BUTTERFLY_TOKEN").empty())
                row["api_key_env"] = "HANABI_BUTTERFLY_TOKEN";
            // A local chat id is for a bridge on this Mac, and the parser
            // drops a whole row that asks for one anywhere else. A
            // Butterfly reached directly over a private network would
            // cost the reader the provider itself over a flag they never
            // typed, so discovery drops the flag and keeps the service.
            const std::string base =
                row.contains("base_url") && row.at("base_url").is_string()
                    ? row.at("base_url").get<std::string>()
                    : std::string{};
            if (row.value("send_chat_id", false) && !loopback(base))
                row.erase("send_chat_id");
        }
    }

    // A relative layout_file resolves against the settings file it was
    // written in. The launch scripts still name that file, so a document
    // Butterfly built from it keeps resolving the way the file did; a
    // Butterfly with no local file behind it answers the address, and
    // its layout paths had better be absolute.
    const std::string local = environment("HANABI_SETTINGS_JSON");
    BackendSettings settings =
        parse_backend_settings(root.dump(), local.empty() ? url : local);
    if (bad_appearance && settings.appearance_error.empty())
        settings.appearance_error =
            "Butterfly sent an appearance that isn't an object, so the "
            "look didn't change.";
    // A legacy file Butterfly couldn't read at all arrives as its
    // detail, with whatever the providers folder held beside it. That's
    // the refused file the direct launch always showed as an unavailable
    // backend, so it becomes the settings error rather than a quiet
    // trip to sample data -- and the providers still ride along.
    if (settings.error.empty()) settings.error = legacy_detail;
    next.error = settings.error;
    held() = std::move(next);
    say(error, settings.error);
    return settings;
}

std::optional<BackendSettings> fetch_settings(const std::string& url,
                                              std::string* error) {
    const auto clean = clean_url(url, error);
    if (!clean) {
        State next;
        next.error = error != nullptr ? *error : "";
        held() = std::move(next);
        return std::nullopt;
    }
    const HttpAnswer answer = ask(*clean, "GET", "/api/butterfly/settings?butterfly=1", {}, 12);
    if (!answer.ok) {
        State next;
        next.url = *clean;
        next.error = failure(*clean, answer);
        held() = std::move(next);
        say(error, held().error);
        return std::nullopt;
    }
    std::string parse_error;
    std::optional<BackendSettings> settings =
        parse_discovery(answer.body, *clean, &parse_error);
    if (!settings) {
        State next;
        next.url = *clean;
        next.error = parse_error;
        held() = std::move(next);
        say(error, parse_error);
        return std::nullopt;
    }
    say(error, parse_error);
    return settings;
}

bool test_provider(const std::string& provider_json, std::string* detail) {
    const auto url = posted_url(detail);
    if (!url) return false;
    const HttpAnswer answer =
        ask(*url, "POST", "/api/butterfly/test", provider_json, 20);
    if (!answer.ok) {
        say(detail, failure(*url, answer));
        return false;
    }
    const json root =
        json::parse(answer.body, nullptr, /*allow_exceptions=*/false);
    if (!root.is_object()) {
        say(detail, "Butterfly answered the test with something this "
                    "client can't read.");
        return false;
    }
    std::string said = sentence(answer.body);
    std::vector<std::string> models;
    if (root.contains("models") && root.at("models").is_array())
        for (const json& model : root.at("models"))
            if (model.is_string() && models.size() < 8)
                models.push_back(model.get<std::string>());
    if (!models.empty()) {
        std::string list;
        for (const std::string& model : models)
            list += (list.empty() ? "" : ", ") + model;
        said += (said.empty() ? "Models: " : " Models: ") + list;
    }
    say(detail, said.empty() ? (root.value("ok", false)
                                     ? "The service answered."
                                     : "The service didn't answer.")
                             : said);
    return root.value("ok", false);
}

bool save_provider(const std::string& provider_json, std::string* error) {
    const auto url = posted_url(error);
    if (!url) return false;
    const HttpAnswer answer =
        ask(*url, "POST", "/api/butterfly/providers", provider_json, 20);
    if (!answer.ok) {
        say(error, failure(*url, answer));
        return false;
    }
    say(error, "");
    return true;
}

namespace {
bool post_plain(const char* path, const std::string& body, std::string* error) {
    const auto url = posted_url(error);
    if (!url) return false;
    const HttpAnswer answer = ask(*url, "POST", path, body, 20);
    if (!answer.ok) {
        say(error, answer.status == 404
                       ? "The running Butterfly is older than this window, "
                         "so it can't do that yet. Restart it and try again."
                       : failure(*url, answer));
        return false;
    }
    say(error, "");
    return true;
}
}  // namespace

bool reload(std::string* error) {
    return post_plain("/api/butterfly/reload", "{}", error);
}

bool diagnose(const std::string& id, std::string* error) {
    json body = json::object();
    if (!id.empty()) body["id"] = id;
    return post_plain("/api/butterfly/diagnose", body.dump(), error);
}

bool save_machine(const std::string& machine_json, std::string* error) {
    return post_plain("/api/butterfly/machines", machine_json, error);
}

std::optional<BackendSettings> refetch(std::string* error) {
    const std::string url = held().url;
    if (url.empty()) {
        say(error, "Hanabi isn't configured with a Butterfly.");
        return std::nullopt;
    }
    return fetch_settings(url, error);
}

std::optional<BackendSettings> launch_settings() {
    const std::string named = environment("HANABI_BUTTERFLY_URL");
    if (!named.empty()) {
        std::string error;
        if (std::optional<BackendSettings> settings =
                fetch_settings(named, &error))
            return settings;
        // Present, with the error, and no endpoints: the one shape
        // main.cpp already turns into the unavailable client. Growing a
        // second unavailable path here would be a second place for the
        // mock to sneak back in.
        BackendSettings refused;
        refused.present = true;
        refused.path = held().url;
        refused.error = error;
        return refused;
    }
    const auto bundled = bundled_url();
    if (!bundled) return std::nullopt;
    std::string error;
    std::optional<BackendSettings> settings = fetch_settings(*bundled, &error);
    if (settings) return settings;
    // The helper answered health and then didn't produce a document.
    // That's a broken bundle rather than a choice anybody made, so the
    // ordinary file gets its turn, and state() keeps the address and
    // the error so Settings can say so and its reload can try again.
    return std::nullopt;
}

}  // namespace api::butterfly
