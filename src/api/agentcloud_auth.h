#pragma once

// Credential minting for the agentcloud orchestrator.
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
// The proxy, the pseudo-host, the verifier identity and the orchestrator host
// all come from the environment. Unset means "not configured", which is what
// keeps the mock the zero-config default rather than something that fails at
// startup on a machine with no proxy.
//
//   HANABI_AC_PROXY_HOST      default 127.0.0.1
//   HANABI_AC_PROXY_PORT      default 10054
//   HANABI_AC_MINT_HOST       proxy-local pseudo-host that mints (required)
//   HANABI_AC_VERIFIER        service identity to mint against (required)
//   HANABI_AC_HOST            orchestrator host for the session socket (required)
//   HANABI_AC_VALIDITY_SECS   default 10800 (3h)

#include <cstdint>
#include <mutex>
#include <string>

#include "../version.h"

namespace api::agentcloud {

struct AuthConfig {
    std::string proxy_host = "127.0.0.1";
    int proxy_port = 10054;
    std::string mint_host;   // no default: internal, comes from env
    std::string verifier;    // no default: internal, comes from env
    std::string host;        // orchestrator, for ws:// — no default
    int validity_secs = 10800;
    // The client app identity (agentcloud spec 1137): the entitlement id of
    // the key this client attributes its calls to, sent as `app_id` on every
    // /ws/chat dial and as `x-agentcloud-app-id` on every HTTP call to the
    // socket host or its web companion. From the selected endpoint in
    // .settings.json or HANABI_AC_APP_ID for an environment endpoint; digits
    // only, and empty sends nothing (the key string itself never goes on the wire).
    std::string app_id;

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

void resolve_web_origin(AuthConfig& cfg, const std::string& override_origin);

// Reads the HANABI_AC_* environment above. Never throws; missing values simply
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
std::string percent_encode(const std::string& s);

inline constexpr const char* kAppIdHeader = "x-agentcloud-app-id";
inline constexpr const char* kAppIdStateHeader = "x-agentcloud-app-id-state";
inline constexpr const char* kErrorCodeHeader = "x-agentcloud-error-code";

// An entitlement id is a decimal number; anything else is not sent.
inline bool is_app_id(const std::string& s) {
    if (s.empty() || s.size() > 20) return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    return true;
}

// The one app identity every transport presents, or nothing when the
// endpoint didn't configure a well-formed one. The dial puts this in its
// query, HTTP puts the same string in kAppIdHeader, and neither reads the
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
// (wire_envelope.h); HTTP has the same fact in kAppIdStateHeader, and it
// names the actual blocker. Empty for any other refusal.
inline std::string app_id_refusal_message(const std::string& code,
                                          const std::string& state,
                                          const std::string& what) {
    if (code != "app_id_not_grandfathered") return {};
    if (state == "registered")
        return "This backend saw Hanabi's registered app id but doesn't "
               "allow it for " + what +
               " (app_id_not_grandfathered). Each route needs its own "
               "allowlist entry, so the socket's entry doesn't cover "
               "this one.";
    if (state == "unregistered")
        return "This backend saw Hanabi's app id but doesn't recognize "
               "its registration, so it won't allow " + what +
               " (app_id_not_grandfathered).";
    if (state == "present" || state == "unverified")
        return "This backend saw Hanabi's app id but its registration or "
               "allowlist doesn't cover " + what +
               " (app_id_not_grandfathered).";
    if (state == "absent" || state == "near_miss" || state == "ill_formed")
        return "No well-formed app id reached this backend for " + what +
               " (app_id_not_grandfathered). Check the selected "
               "endpoint's app_id.";
    return "This backend doesn't accept Hanabi's app id for " + what +
           " (app_id_not_grandfathered), and it didn't say whether it "
           "saw one.";
}

// The mint request. `lowbox=false` is said outright, never left to a
// default: a lowbox credential carries an agent identity, and everything
// the person types in this app would then journal as another agent's relay
// (the reference measured exactly that in its own journal rows). Both
// credentials this client mints -- the orchestrator's and the web app's --
// go through here, so neither can drift back on its own.
inline std::string mint_path(const AuthConfig& cfg) {
    return "/create?lowbox=false&verifiers=" + percent_encode(cfg.verifier) +
           "&validity_period=" + std::to_string(cfg.validity_secs);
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

// A declaration as the query carries it. The orchestrator form-decodes the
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
// orchestrator's record of which client a connection came from. A product
// and a version, nothing about the person or the session.
inline std::string user_agent() {
    return std::string("Hanabi/") + hanabi::kVersion + " (macOS)";
}

// The orchestrator's chat socket for this config.
//
// `mux=1` is not optional: this client already speaks the multiplexed
// envelope, and the orchestrator can refuse an unmarked dial before the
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

}  // namespace api::agentcloud
