#pragma once

// Named backend endpoints from a local .settings.json.
//
// The file is deliberately local and gitignored: it can name deployment
// hosts, an app id and a static HTTP token, none of which belong in the
// repository. This layer only finds, parses and validates it. It never
// prints a value back in an error, because an error is exactly the text a
// reader pastes into a bug report.

#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../appearance_overrides.h"
#include "journal_auth.h"
#include "client.h"

namespace api {

inline constexpr const char* kMockEndpointId = "mock";
inline constexpr const char* kEnvironmentEndpointId = "environment";

struct BackendEndpoint {
    std::string id;
    std::string name;
    std::string type;  // the client's existing names: "journal" or "http"

    // Socket fields, in AuthConfig's own vocabulary.
    std::string host;
    std::string mint_host;
    std::string verifier;
    std::string app_id;  // digits, kept as a string so JSON cannot round it
    std::string proxy_host = "127.0.0.1";
    int proxy_port = 10054;
    int validity_secs = 10800;
    std::string web_origin;
    std::string web_verifier;
    // Optional deployment wire names; empty keeps AuthConfig's generic
    // default. See journal_auth.h.
    std::string credential_kind;
    std::string credential_header;
    std::string auth_cookie;
    std::string csrf_header;
    std::string app_id_header;
    std::string app_id_state_header;
    std::string error_code_header;
    std::string mint_path;
    std::map<std::string, std::string> wire_names;
    std::map<std::string, std::string> wire_aliases;
    std::map<std::string, std::string> wire_prefixes;
    std::map<std::string, std::string> wire_tokens;
    std::map<std::string, std::string> wire_queries;
    std::map<std::string, std::string> link_preview_urls;
    std::string file_image_path;

    // HTTP fields, in Config's own vocabulary.
    std::string base_url;
    std::string token;

    // The type exactly as the file spelled it, when that spelling isn't
    // one this build uses. Only the cache key reads it: the fields settle
    // the transport, but a cache written under the older spelling is
    // still this endpoint's catalog and transcripts, and renaming the
    // transport shouldn't leave a refused pane with no saved copy.
    std::string stored_type;

    // Where links to this backend's web app go. Empty means links stay off
    // for this endpoint; another endpoint's base is never borrowed.
    std::string web_base_url;

    [[nodiscard]] journal::AuthConfig auth_config() const;
    // The disk-cache identity. The id alone is not enough: repointing an
    // endpoint at another host must not inherit the old host's catalog.
    [[nodiscard]] std::string cache_key() const;
};

// A plugin store named by the local file. The token is why this spelling
// exists beside the URLs somebody adds in Settings: a credential belongs in
// a gitignored local file, never in the settings store the app exports.
struct StoreEndpoint {
    std::string url;
    std::string token;
};

// One named route under a web panel, which is one sidebar row and one tab
// a reader can open. The path is absolute and same-origin by construction
// (web_panel_payload.h says exactly what that refuses), so a link can name
// a page of the service the reader configured and nothing else.
struct WebPanelLink {
    std::string id;
    std::string name;
    std::string path;
};

// A web service the reader wants as panels beside their conversations:
// their mail, a dashboard, a link somebody shared with them. The address
// is theirs, which is why it lives in this gitignored file and nowhere
// else -- the program knows how to hold a web view open, and it doesn't
// know or need to know whose page is in it. Unlike a plugin, a panel gets
// no bridge and no injected script. It's a browser window with its own
// login, shared by every tab of that panel, and that's the whole contract.
struct WebPanel {
    std::string id;
    std::string name;
    std::string url;
    std::string placement = "panel";  // the one spelling, for now
    // Accepted so a file written for the drawer still opens. A panel is a
    // tab in the layout now, so the layout decides how wide it is.
    int width = 920;
    std::vector<WebPanelLink> links;

    [[nodiscard]] const WebPanelLink* link(const std::string& wanted) const {
        for (const WebPanelLink& held : links)
            if (held.id == wanted) return &held;
        return nullptr;
    }
};

// A chat provider the reader names themselves: a model server that
// speaks the widely used OpenAI-shaped chat completions API, local or
// hosted. Hanabi ships no providers and knows no addresses, the same
// rule web panels keep. Unlike a panel, a provider gets native chats:
// the chats live on this Mac (api/chat_providers.h), and the server only
// ever sees a conversation when a message in it is sent.
//
// The key, when there is one, comes from exactly one place. `api_key_env`
// names an environment variable read at request time, which keeps the
// key itself out of every file. `api_key` is for a reader who would
// rather keep it in this gitignored file; nothing logs it either way.
struct ChatProvider {
    std::string id;
    std::string name;
    std::string kind = "openai_compat";  // the one spelling, for now
    // The API root, usually ending in /v1. https, or http on this Mac
    // or on the reader's Tailscale network, with no credentials, query
    // or fragment in it.
    std::string base_url;
    std::string api_key;
    std::string api_key_env;
    std::string model;                  // empty takes models.front()
    std::vector<std::string> models;    // what the picker offers
    // A bridge running on this Mac may need to know which of Hanabi's
    // chats a completion belongs to, because the service behind it keeps
    // conversations of its own and two chats can hold identical words.
    // The row asks outright, and the parser only allows it on a loopback
    // address, so a hosted server never learns a local chat id.
    bool send_chat_id = false;

    [[nodiscard]] std::string default_model() const {
        if (!model.empty()) return model;
        return models.empty() ? std::string() : models.front();
    }
};

struct BackendSettings {
    bool present = false;
    std::string path;
    std::string error;  // plain, value-free; endpoints may still be usable
    std::string default_endpoint;
    std::vector<BackendEndpoint> endpoints;
    std::vector<StoreEndpoint> stores;
    std::vector<WebPanel> web_panels;
    // A bad panel row drops that row and says so here, the way a bad look
    // does. Refusing the file would cost the reader their backend over a
    // typo in a bookmark.
    std::string web_panels_error;  // plain, value-free, first one only
    std::vector<ChatProvider> chat_providers;
    // A bad provider row drops that row alone, for the same reason a bad
    // panel does. Value-free matters more here than anywhere: one of
    // these fields can be a key.
    std::string chat_providers_error;  // plain, value-free, first one only
    // A layout document to import read-only at startup, as the reader wrote
    // it (`~` still in it). The path is theirs entirely; nothing here knows
    // where another program keeps its state. It survives a refusal elsewhere
    // in the file, because a typo in an endpoint shouldn't also cost a window.
    std::string layout_file;
    // Appearance the reader wrote in the same file (appearance_overrides.h).
    // A layout carries windows and nothing about how they looked, so this is
    // how a setup comes across whole. It survives a refusal in an endpoint
    // for the same reason the layout does, and a bad appearance key is
    // dropped on its own with `appearance_error` saying so, because a typo
    // in a theme name shouldn't cost anybody their backend.
    hanabi::appearance_file::Overrides appearance;
    std::string appearance_error;  // plain, value-free, first one only

    [[nodiscard]] const BackendEndpoint* find(const std::string& id) const;
    [[nodiscard]] const WebPanel* web_panel(const std::string& id) const;
    [[nodiscard]] const ChatProvider* chat_provider(const std::string& id) const;
};

// Candidate files in the exact order the loader tries them:
//   1. $HANABI_SETTINGS_JSON, when set (and nothing else, even if missing)
//   2. <cwd>/.settings.json
//   3. <executable parent>/.settings.json
//   4. the repo root above the cwd, then the repo root above the executable
//      (the nearest ancestor of each that holds .git)
// Duplicates collapse. The explicit variable is how tests stay isolated from
// a developer's real file without learning a test-only spelling.
std::vector<std::filesystem::path> backend_settings_candidates(
    const std::filesystem::path& cwd,
    const std::filesystem::path& executable_parent,
    const std::string& explicit_path = {});

BackendSettings parse_backend_settings(const std::string& text,
                                       const std::string& path);
BackendSettings load_backend_settings(
    const std::filesystem::path& cwd,
    const std::filesystem::path& executable_parent,
    const std::string& explicit_path = {});
// The running process's cwd, executable and environment.
BackendSettings load_backend_settings();

struct EndpointSelection {
    std::string id;     // "mock" or an endpoint id; empty on error
    std::string error;  // only an explicit override can produce one
};

// One launch's choice: an explicit override first ("default" means the
// file's default), then the choice Settings remembers, then the file's
// default. A remembered id the file no longer has falls through quietly --
// the reader edited their file, and the default is the answer they left.
// A bad override is different: somebody typed it for this launch, so it is
// refused in words rather than replaced.
EndpointSelection select_backend_endpoint(const BackendSettings& settings,
                                          const std::string& remembered,
                                          const std::string& override_id = {});

// The endpoint the old environment describes, when it describes one. This
// keeps HANABI_JOURNAL_* and the HTTP config working with no file, and gives the
// picker a way back after a trip to Mock.
std::optional<BackendEndpoint> environment_endpoint(const Config& cfg);

// Build exactly the client an endpoint names. There is no mock fallback in
// here: validation already happened, and quietly showing sample data for a
// named backend is the failure this feature exists to remove. `base`
// supplies the generic HTTP field mapping and paths from config/environment;
// the endpoint's own address and token always replace its.
std::unique_ptr<Client> make_endpoint_client(const BackendEndpoint& endpoint,
                                             const Config& base);
// A client that answers every read with the configuration error.
std::unique_ptr<Client> make_unavailable_client(std::string error);

}  // namespace api
