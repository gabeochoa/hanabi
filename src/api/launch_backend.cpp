#include "launch_backend.h"

#include <cstdlib>
#include <utility>

#include "chat_providers.h"
#include "disk_cache.h"
#include "token_store.h"

namespace api {

LaunchBackend launch_backend(BackendSettings settings,
                             const std::string& remembered,
                             bool touch_cache) {
    LaunchBackend out;
    Config cfg = Config::from_env();

    // A previously-authed user is silently logged in. If a token is
    // persisted at ~/.config/hanabi/token.json, adopt it (unless a
    // static HANABI_TOKEN already set one via env -- that takes
    // precedence) and select the http backend so the flow never
    // re-prompts. The token value is never logged.
    if (cfg.token.empty()) {
        const StoredToken stored = load_token();
        if (stored.valid()) {
            cfg.token = stored.access_token;
            if (cfg.backend != "http" && cfg.http_ready())
                cfg.backend = "http";
        }
    }

    // Named endpoints first, the old environment when there's no file.
    // A malformed file gets an unavailable client and its error,
    // never sample data dressed as the backend it named.
    out.config = cfg;
    out.settings = std::move(settings);
    // A file that only names a layout, a look, a web panel or a chat
    // provider doesn't describe a backend, so it doesn't replace one.
    // A file that tried to and got it wrong still does, error and all.
    // A Butterfly document keeps both halves of that rule: a Butterfly
    // that didn't answer arrives present with its error and becomes
    // the unavailable client below, while one holding only chat
    // services doesn't invent a journal backend -- or refuse the mock
    // and environment the same settings in a file would have kept.
    out.endpoint_file =
        out.settings.present &&
        (!out.settings.endpoints.empty() || !out.settings.error.empty());
    if (!out.endpoint_file) {
        if (auto env = environment_endpoint(cfg))
            out.settings.endpoints.push_back(std::move(*env));
        // What the environment itself would have started, before a
        // remembered choice or a one-launch override has its say.
        const std::string env_label = make_client(cfg)->backend_label();
        out.settings.default_endpoint =
            env_label == "mock" ? kMockEndpointId : kEnvironmentEndpointId;
    }
    const char* override_id = std::getenv("HANABI_BACKEND_ENDPOINT");
    // An explicit HANABI_BACKEND=mock still means Mock for this launch.
    // Every gate and capture script says it that way, and a developer's
    // endpoint file must not turn their fixtures live.
    const char* backend_env = std::getenv("HANABI_BACKEND");
    const std::string override_value =
        override_id != nullptr && *override_id != '\0' ? override_id
        : backend_env != nullptr && std::string(backend_env) == "mock"
            ? "mock"
            : "";
    // `make live` names the environment outright, and Butterfly may hold
    // journal services of its own beside it. The explicit name has to
    // keep meaning the socket this launch configured, rather than
    // becoming unknown because a providers folder exists.
    if (override_value == kEnvironmentEndpointId &&
        out.settings.find(override_value) == nullptr) {
        if (auto env = environment_endpoint(cfg))
            out.settings.endpoints.push_back(std::move(*env));
    }
    const EndpointSelection choice =
        out.settings.error.empty() || override_value == "mock"
            ? select_backend_endpoint(out.settings, remembered,
                                      override_value)
            : EndpointSelection{{}, out.settings.error};
    out.error = choice.error;
    out.endpoint_id = choice.id;
    const BackendEndpoint* endpoint = out.settings.find(choice.id);
    const auto cache = [touch_cache](const std::string& key, bool migrate) {
        if (touch_cache) disk_cache::set_namespace(key, migrate);
    };
    if (!choice.error.empty()) {
        out.client = with_chat_providers(
            make_unavailable_client(choice.error), out.settings);
        cache("endpoint:unavailable", false);
    } else if (endpoint != nullptr) {
        out.client = with_chat_providers(
            make_endpoint_client(*endpoint, cfg), out.settings);
        out.web_base_url = endpoint->web_base_url;
        // The environment's own HTTP launch keeps its old cache and the
        // one-time flat migration. Every named endpoint, and a
        // remembered trip away from the default, gets its own namespace
        // and adopts nothing.
        if (!out.endpoint_file &&
            choice.id == out.settings.default_endpoint) {
            if (endpoint->type == "http" && touch_cache)
                disk_cache::set_namespace(cfg.base_url);
        } else {
            cache(endpoint->cache_key(), false);
        }
    } else {
        out.client =
            with_chat_providers(make_client(Config{}), out.settings);
        // Mock has no endpoint record to carry a web base, so the
        // ordinary configured one still applies. A selected endpoint
        // above keeps its own, empty included, and never borrows this.
        out.web_base_url = cfg.web_base_url;
        if (out.endpoint_file || choice.id != out.settings.default_endpoint)
            cache("endpoint:mock", false);
    }
    return out;
}

}  // namespace api
