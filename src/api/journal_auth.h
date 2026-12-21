#pragma once

// Credential minting for the journal server.
//
// There is no device-code flow here and no stored secret. On a managed machine
// a local forward proxy mints a short-lived token on demand, and possession of
// the device is the whole of the authentication — so sign-in is invisible and
// there is nothing for the app to persist or for a Settings pane to show.
//
// The mint is an ordinary plaintext GET aimed at a proxy-local pseudo-host, so
// it goes through cpp-httplib like everything else; only the session socket
// needs the Obj-C seam (ws_socket.h). It must NOT be tunnelled: CONNECT
// semantics would make TLS end-to-end and prevent the proxy from injecting the
// device identity that authenticates the call.
//
// NOTHING HERE IS HARDCODED, deliberately and per this repo's standing rule.
// The proxy, the pseudo-host, the verifier identity and the journal server host
// all come from the environment. Unset means "not configured", which is what
// keeps the mock the zero-config default rather than something that fails at
// startup on a machine with no proxy.
//
//   HANABI_JOURNAL_PROXY_HOST      default 127.0.0.1
//   HANABI_JOURNAL_PROXY_PORT      default 10054
//   HANABI_JOURNAL_MINT_HOST       proxy-local pseudo-host that mints (required)
//   HANABI_JOURNAL_VERIFIER        service identity to mint against (required)
//   HANABI_JOURNAL_HOST            journal server host for the session socket (required)
//   HANABI_JOURNAL_VALIDITY_SECS   default 10800 (3h)
//   HANABI_JOURNAL_WEB_ORIGIN      web companion host (optional)
//   HANABI_JOURNAL_WEB_VERIFIER    its service identity (with the origin)
//
// The wire names below have generic defaults, and a deployment whose
// credential provider or web companion spells one differently names its
// own in local configuration. That keeps deployment vocabulary beside the
// hosts and identities it belongs with, instead of compiling it into a
// client other servers are meant to speak to.

#include <cctype>
#include <cstdint>
#include <mutex>
#include <map>
#include <string>

#include "../version.h"

namespace api::journal {

struct AuthConfig {
    std::string proxy_host = "127.0.0.1";
    int proxy_port = 10054;
    std::string mint_host;   // no default: deployment configuration
    std::string verifier;    // no default: deployment configuration
    std::string host;        // journal server, for ws:// — no default
    int validity_secs = 10800;
    // The client app identity: the registration id of the key this client
    // attributes its calls to, sent as `app_id` on every /ws/chat dial and
    // in `app_id_header` on every HTTP call to the
    // socket host or its web companion. From the selected endpoint in
    // .settings.json or HANABI_JOURNAL_APP_ID for an environment endpoint; digits
    // only, and empty sends nothing (the key string itself never goes on the wire).
    std::string app_id;

    // Deployment wire names. The defaults are Hanabi's public contract
    // (docs/SERVER_API.md section 5.1); local configuration can replace any
    // of them without changing the client.
    std::string credential_kind = "token";
    std::string credential_header = "x-hanabi-credential";
    std::string auth_cookie = "hanabi_credential";
    std::string csrf_header = "x-hanabi-csrf";
    std::string app_id_header = "x-hanabi-app-id";
    std::string app_id_state_header = "x-hanabi-app-id-state";
    std::string error_code_header = "x-hanabi-error-code";
    // The credential provider's path, with {verifier} and {validity}
    // replaced by the client. A provider that needs another query parameter
    // puts it here, in local configuration, rather than in this repository.
    std::string mint_path =
        "/create?verifiers={verifier}&validity_period={validity}";
    // The rest of a deployment's vocabulary (wire_names.h): Hanabi's
    // GraphQL and journal names mapped to the server's, whole documents
    // whose shape differs, the tracker picture route, and the address a
    // link preview asks about for each kind. Empty is the generic
    // contract exactly as documented.
    std::map<std::string, std::string> wire_names;
    // Extra server spellings for the way in, and prefixes for tokens
    // whose tail is data (wire_names.h says why one map can't say both).
    std::map<std::string, std::string> wire_aliases;
    std::map<std::string, std::string> wire_prefixes;
    std::map<std::string, std::string> wire_tokens;
    std::map<std::string, std::string> wire_queries;
    std::map<std::string, std::string> link_preview_urls;
    std::string file_image_path = "/api/tracker-file-image";

    // Every required field present. False means "run the mock".
    [[nodiscard]] bool configured() const {
        return !mint_host.empty() && !verifier.empty() && !host.empty();
    }

    std::string web_origin;
    std::string web_verifier;
    [[nodiscard]] bool web_configured() const {
        return configured() && !web_origin.empty() && !web_verifier.empty();
    }
    [[nodiscard]] AuthConfig web_auth() const {
        AuthConfig w = *this;
        w.verifier = web_verifier;
        w.host = web_origin;
        return w;
    }
};

// The web companion exists only when local configuration names both its
// host and the identity its credential is minted against. The client never
// infers either from the journal host: there is no standard deployment for
// it to know.
inline void resolve_web_origin(AuthConfig& cfg, const std::string& origin,
                               const std::string& verifier) {
    cfg.web_origin.clear();
    cfg.web_verifier.clear();
    if (origin.empty() || verifier.empty()) return;
    cfg.web_origin = origin;
    cfg.web_verifier = verifier;
}

// Reads the HANABI_JOURNAL_* environment above. Never throws; missing values simply
// leave the config unconfigured().
AuthConfig auth_config_from_env();

// A minted credential and the moment it stops being usable.
struct Token {
    std::string value;
    int64_t expires_at = 0;  // unix seconds
    [[nodiscard]] bool empty() const { return value.empty(); }
};

// Mints one token. Returns an empty Token on any failure — the caller decides
// whether that is fatal, because on a machine with no proxy it simply is not.
// `error` is filled with a human-readable reason when it fails.
Token mint_token(const AuthConfig& cfg, std::string* error);

// Caches a token and re-mints once it is inside the renew skew. The reference
// client uses five minutes; a token that expires mid-request costs a whole
// reconnect, so renewing early is much cheaper than renewing late.
class TokenCache {
   public:
    explicit TokenCache(AuthConfig cfg) : cfg_(std::move(cfg)) {}
    TokenCache(AuthConfig cfg, Token token)
        : cfg_(std::move(cfg)), token_(std::move(token)) {}

    // Cached token, minting if absent or near expiry. Empty on failure.
    Token get(std::string* error);

    // Drops the cached token so the next get() re-mints. Call when the server
    // rejects a token the client still believed was valid — the clocks can
    // disagree, and the server's opinion is the one that counts.
    void invalidate();

    void seed(Token token);
    // What is cached right now, minting nothing. A worker thread seeds
    // itself from this, so subscribing never mints on the caller's thread.
    Token cached() const;

    [[nodiscard]] const AuthConfig& config() const { return cfg_; }

   private:
    mutable std::mutex mu_;
    AuthConfig cfg_;
    Token token_;
};

// Percent-encodes a query value. Exposed for the unit test: the verifier
// contains a colon, and getting that wrong is a 400 with an opaque body.
inline std::string percent_encode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (const unsigned char c : s) {
        // RFC 3986 unreserved set. Everything else is escaped, which for the
        // verifier means a colon in a service identity becomes %3A.
        if (std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' ||
            c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0xF]);
            out.push_back(hex[c & 0xF]);
        }
    }
    return out;
}

// A configured wire name has to survive a JSON key, a cookie, and an HTTP
// header without quoting. This is deliberately narrower than any one of
// those grammars, because one spelling rule is easier to explain than three.
inline bool is_wire_name(const std::string& s) {
    if (s.empty() || s.size() > 128) return false;
    for (const unsigned char c : s) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return false;
    }
    return true;
}

inline bool is_mint_path(const std::string& s) {
    return s.size() <= 512 && !s.empty() && s.front() == '/' &&
           s.find_first_of(" \t\r\n#") == std::string::npos &&
           s.find("{verifier}") != std::string::npos &&
           s.find("{validity}") != std::string::npos;
}

// A registration id is a decimal number; anything else is not sent.
inline bool is_app_id(const std::string& s) {
    if (s.empty() || s.size() > 20) return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    return true;
}

// The one app identity every transport presents, or nothing when the
// endpoint didn't configure a well-formed one. The dial puts this in its
// query, HTTP puts the same string in app_id_header, and neither reads the
// raw field on its own: the allowlist is per operation, so a value that
// drifted between transports would read as one route working and another
// refusing, with nothing on the wire to explain it.
inline std::string configured_app_id(const AuthConfig& cfg) {
    return is_app_id(cfg.app_id) ? cfg.app_id : std::string{};
}

// What an HTTP allowlist refusal means, from the state the server echoed
// beside it. The body uses one sentence for an absent, unregistered and
// merely unallowlisted id, and that sentence says the call "has none" in
// all three cases -- which is how a correct export reads as a missing
// one. The socket learned to say this from its connection hello
// (wire_envelope.h); HTTP has the same fact in app_id_state_header, and it
// names the actual blocker. Empty for any other refusal.
inline std::string app_id_refusal_message(const std::string& code,
                                          const std::string& state,
                                          const std::string& what) {
    if (code != "app_id_not_allowed") return {};
    if (state == "registered")
        return "This backend saw Hanabi's registered app id but doesn't "
               "allow it for " + what +
               " (app_id_not_allowed). Each route needs its own "
               "allowlist entry, so the socket's entry doesn't cover "
               "this one.";
    if (state == "unregistered")
        return "This backend saw Hanabi's app id but doesn't recognize "
               "its registration, so it won't allow " + what +
               " (app_id_not_allowed).";
    if (state == "present" || state == "unverified")
        return "This backend saw Hanabi's app id but its registration or "
               "allowlist doesn't cover " + what +
               " (app_id_not_allowed).";
    if (state == "absent" || state == "near_miss" || state == "ill_formed")
        return "No well-formed app id reached this backend for " + what +
               " (app_id_not_allowed). Check the selected "
               "endpoint's app_id.";
    return "This backend doesn't accept Hanabi's app id for " + what +
           " (app_id_not_allowed), and it didn't say whether it "
           "saw one.";
}

// The mint request, from the configured template. Both credentials this
// client mints -- the journal server's and the web companion's -- go through
// here, so a deployment parameter can't apply to one and drift off the other.
inline std::string mint_path(const AuthConfig& cfg) {
    std::string out = is_mint_path(cfg.mint_path)
                          ? cfg.mint_path
                          : "/create?verifiers={verifier}&validity_period={validity}";
    const auto replace = [&](const std::string& key, const std::string& value) {
        for (std::size_t at = 0; (at = out.find(key, at)) != std::string::npos;)
            out.replace(at, key.size(), value), at += value.size();
    };
    replace("{verifier}", percent_encode(cfg.verifier));
    replace("{validity}", std::to_string(cfg.validity_secs));
    return out;
}

// What this client calls itself on the dial. The server's grammar is a
// lower-case product token and an optional version coordinate; a version
// character off [A-Za-z0-9._+-] is dropped and the coordinate is capped at
// 64, so the declaration never leaves the grammar, and an empty coordinate
// declares the product alone (the reference's declaration rule).
inline std::string client_declaration(const std::string& version) {
    std::string coordinate;
    for (char c : version) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                        c == '+' || c == '-';
        if (ok && coordinate.size() < 64) coordinate.push_back(c);
    }
    return coordinate.empty() ? "hanabi" : "hanabi/" + coordinate;
}

// A declaration as the query carries it. The server form-decodes the
// query, so a bare `+` would arrive as a space and take the declaration off
// its grammar; everything but the unreserved characters and `/` is escaped,
// which is why this is not percent_encode (that escapes the slash too).
inline std::string dial_query_value(const std::string& declaration) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : declaration) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '.' ||
                        c == '_' || c == '~' || c == '/';
        if (ok) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0xF]);
        }
    }
    return out;
}

// The upgrade's User-Agent, said explicitly because it is the
// server's record of which client a connection came from. A product
// and a version, nothing about the person or the session.
inline std::string user_agent() {
    return std::string("Hanabi/") + hanabi::kVersion + " (macOS)";
}

// The journal server's chat socket for this config.
//
// `mux=1` is not optional: this client already speaks the multiplexed
// envelope, and the server can refuse an unmarked dial before the
// upgrade. What the marker also changes is how a session's end arrives --
// a `detached` message on the subscription instead of a close, which the
// frame queue turns back into a close (api/wire_envelope.h).
// `corr=1&caps=corr_v1` asks for the connection hello, because two
// capability tokens ride that hello and no attach reply: a client that
// never asks can never learn them. The app identity rides along only when
// one is configured, as before.
inline std::string ws_chat_url(const AuthConfig& cfg) {
    std::string url = "ws://" + cfg.host + "/ws/chat?v=1";
    if (const std::string id = configured_app_id(cfg); !id.empty())
        url += "&app_id=" + id;
    url += "&mux=1&client=" +
           dial_query_value(client_declaration(hanabi::kVersion)) +
           "&corr=1&caps=corr_v1";
    return url;
}

}  // namespace api::journal
