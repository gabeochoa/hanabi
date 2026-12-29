#pragma once

// Generic REST adapter. This class is deliberately dumb: it knows how to do an
// authenticated GET and pull a configurable set of JSON field names out of the
// response. It has NO knowledge of any specific service — every URL, path,
// header, and field name comes from `Config` (populated from the environment
// at runtime). Nothing about a real endpoint is compiled into this repo.
//
// Networking uses the header-only cpp-httplib bundled under vendor/. If the
// backend is not fully configured, construction still succeeds but calls
// return a clean failure Result (the app then shows an error and the user can
// fall back to the mock backend).

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"
#include "auth.h"
#include "client.h"

namespace api {

// One JSON request against a configured base URL, for the clients that aren't
// the conversation backend (the plugin store). It lives here rather than in a
// second networking unit because the TLS initialization and its mutex are
// process-wide facts one file already owns. `follow_redirects` is the
// caller's choice: a backend somebody configured may legitimately redirect,
// while a store API that redirects is a store pointing the client somewhere
// it wasn't configured to go.
struct HttpAnswer {
    bool ok = false;
    int status = 0;
    std::string body;
    std::string error;
};
HttpAnswer http_request(const std::string& method, const std::string& base_url,
                        const std::string& path, const std::string& token,
                        const std::string& body = {}, int read_timeout_secs = 10,
                        bool follow_redirects = false, std::size_t max_body = 4u << 20);

// One streaming request against a configured base URL, for a reply that
// arrives over minutes rather than in one answer. It lives here for the
// same reason http_request does -- the TLS initialization is a
// process-wide fact -- but it does NOT take http_request's mutex, which
// holds for a whole request and would stop every other fetch for the
// length of a turn. The long-lived event stream already keeps its own
// path for exactly that reason; this is the same shape, once.
//
// Bytes of a 2xx answer go to `on_bytes` as they land, and answering
// false stops the read. `should_stop` is watched beside the read,
// because a server that's still thinking sends nothing for a callback
// to refuse, and Stop has to work then too. A non-2xx answer never reaches the callback:
// its status and a capped body come back instead, because a refusal's
// JSON isn't a reply and a caller shouldn't have to tell the two apart
// mid-stream. Redirects are not followed, since the request can carry
// a bearer key and a redirect would carry it somewhere the reader
// didn't configure.
struct HttpStreamAnswer {
    bool ok = false;       // a 2xx answer arrived (stopped counts)
    int status = 0;
    std::string content_type;
    std::string body;      // the capped body of a non-2xx answer
    std::string error;     // transport weather, when nothing answered
    bool stopped = false;  // the callback asked to stop
};
HttpStreamAnswer http_stream_request(
    const std::string& method, const std::string& base_url,
    const std::string& path, const std::string& token,
    const std::string& body,
    const std::function<bool(const char* data, std::size_t len)>& on_bytes,
    int read_timeout_secs = 120,
    const std::string& accept = "text/event-stream",
    const std::function<bool()>& should_stop = {});

// The send body every HTTP route shares. The idempotency key is the
// message's own identity, minted once when the reader pressed Return
// and kept on disk with the outbox entry, so a retry after a
// connection died mid-answer is recognisably the same message rather
// than a second one. It sits outside the config-mapped fields on
// purpose: a server that deduplicates has to know where to look
// (docs/SERVER_API.md 3.5), and one that doesn't ignores it.
inline std::string http_send_body(const Config& cfg,
                                  const std::string& session_id,
                                  const std::string& text,
                                  const std::string& idempotency_key) {
    nlohmann::json body;
    if (!session_id.empty()) body[cfg.field_session_id] = session_id;
    body[cfg.field_prompt] = text;
    if (!idempotency_key.empty()) body["idempotency_key"] = idempotency_key;
    return body.dump();
}

class HttpClient : public Client {
  public:
    explicit HttpClient(Config cfg) : cfg_(std::move(cfg)) {}

    std::string backend_label() const override { return "http"; }

    Result<std::vector<SessionSummary>> list_sessions() override;
    Result<Session> get_session(const std::string& id) override;

    // MEMORY-LIGHT windowed fetch: GET messages_path with "?limit=N" appended
    // (correctly, whether or not the path already carries a query), returning
    // only the newest N messages + Session::has_more_older parsed from the
    // response's "hasMore" flag. limit <= 0 => the full transcript (no query),
    // identical to get_session(id). This is how the loader opens a thread at
    // the bottom cheaply, and how "load older" re-fetches the whole transcript.
    Result<Session> get_session(const std::string& id, int limit) override;

    // Kickoff: POST the prompt to the configured chat path with NO session id;
    // read the new session id out of the response. Requires cfg.send_ready().
    Result<std::string> create_session(const std::string& prompt) override;

    // Reply: POST the prompt to the configured chat path WITH the session id;
    // read the assistant message out of the response. Requires cfg.send_ready().
    Result<Message> send_message(const std::string& session_id,
                                 const std::string& prompt) override;

    // Steer: POST the prompt to the configured STEER path WITH the session id
    // (body { field_session_id, field_prompt }, reusing the send mapping), to
    // interrupt / redirect a currently-running agent. Requires cfg.steer_ready()
    // — reports a clean failure otherwise. Routes through post_json, so the
    // origin-absolute "//path" convention (resolve_target) applies. The reply
    // is parsed exactly like send_message's (single object / array / wrapped).
    Result<Message> steer(const std::string& session_id,
                          const std::string& prompt) override;

    // The loader's overloads, which carry the message's identity. The
    // base class would drop it on the way to the text-only calls above.
    Result<Message> send_message(const std::string& session_id,
                                 const OutgoingMessage& message) override;
    Result<Message> steer(const std::string& session_id,
                          const OutgoingMessage& message) override;

    // The http backend can send only when a chat path is configured.
    bool supports_send() const override { return cfg_.send_ready(); }

    // The http backend can STEER only when a steer path is configured.
    bool supports_steer() const override { return cfg_.steer_ready(); }

    // The http backend can STREAM only when a stream path is configured.
    bool supports_stream() const override { return cfg_.stream_ready(); }

    // The http backend can SUBSCRIBE to live events only when an events path
    // is configured.
    bool supports_events() const override { return cfg_.events_ready(); }

    // The http backend can read settings only when a settings path is set.
    bool supports_settings() const override { return cfg_.settings_ready(); }

    // Read user settings/config (feature #4). GETs the configured settings_path
    // (e.g. /whoami) and maps the response onto UserSettings via the config's
    // field_settings_* mapping. Requires cfg.settings_ready(); reports a clean
    // failure otherwise (never crashes). Read-only.
    Result<UserSettings> get_settings() override;

    // The http backend can WRITE settings only when a settings_update_path is
    // configured (empty by default => off). No real endpoint is compiled in —
    // this activates purely from the user's local config.
    bool supports_settings_write() const override {
        return cfg_.settings_write_ready();
    }

    // Push local user settings to the backend (feature: web-matches-local
    // sync). PUTs the configured settings_update_path with the settings JSON.
    // Requires cfg.settings_write_ready(); returns false (no error surfaced)
    // otherwise so local-only persistence still works. Best-effort.
    bool update_settings(const UserSettings& s) override;

    // Subscribe to a session's live event stream over SSE (on a worker thread).
    // POSTs/GETs the configured events path (with {id} substituted) and feeds
    // the text/event-stream response through parse_events_frame, invoking the
    // sink's on_activity for every meaningful (non-telemetry) event. Returns an
    // RAII handle that owns the worker thread + a stop flag; destroying it (or
    // calling stop()) joins the worker. TLS-guarded like send_message_streaming
    // — an https origin without a TLS build reports on_error and stops. Caps
    // reconnects so a persistently-failing stream doesn't spin forever.
    std::unique_ptr<EventSubscription> subscribe_events(
        const std::string& session_id, EventSink sink) override;

    // Stream a reply over SSE (Phase STREAM). POSTs the prompt to the
    // configured stream path and parses the text/event-stream response into
    // StreamEvents via the config-mapped event field names, driving `sink` as
    // frames arrive. TLS-guarded like post_json. When streaming is not
    // configured this is never reached (supports_stream() gates it) — the
    // base-class fallback (send_message + on_done) covers a non-streaming http
    // backend.
    void send_message_streaming(const std::string& session_id,
                                const std::string& prompt,
                                const StreamSink& sink) override;

    // The overload the loader actually calls: it always sends an
    // OutgoingMessage, so without this the base-class synchronous fallback
    // runs and an http endpoint never streams. Fresh turns ride the SSE path
    // above with the message text — the HTTP contract (docs/SERVER_API.md)
    // carries no attachments, launch tuning, node or title, and a reply
    // to an existing session leaves those alone anyway; the words and the
    // message's idempotency key are everything the contract allows. An
    // interrupt rides the
    // synchronous steer path, exactly as the base overload does.
    void send_message_streaming(const std::string& session_id,
                                const OutgoingMessage& message,
                                const StreamSink& sink) override;

    // Kick off a NEW session from a full OutgoingMessage. The base refuses
    // any launch tuning, but the kickoff boundary stamps the stored effort
    // default ("high" out of the box) on every create — a pin nobody chose
    // per-thread. That default is dropped rather than refused; anything that
    // remains (a model, a non-default effort, a Sensitive birth, a compaction
    // boundary) was chosen and still says it isn't supported, and files are
    // refused like the base (the contract carries no attachments).
    Result<CreateOutcome> create_with_message(
        const OutgoingMessage& message, const StreamSink& sink) override;

  private:
    Result<std::string> create_session(const std::string& prompt,
                                       const std::string& idempotency_key);
    Result<Message> post_send(const std::string& path,
                              const std::string& session_id,
                              const std::string& text,
                              const std::string& idempotency_key,
                              const char* unconfigured);
    void stream_reply(const std::string& session_id, const std::string& text,
                      const std::string& idempotency_key,
                      const StreamSink& sink);

    // Perform an authenticated GET against base_url + path. Returns the raw
    // body on success. Implemented in http_client.cpp.
    Result<std::string> get(const std::string& path);

    // Perform an authenticated POST of a JSON `body` against base_url + path.
    // Returns the raw response body on success. TLS-guarded exactly like get().
    Result<std::string> post_json(const std::string& path,
                                  const std::string& body);

    Config cfg_;
};

// Build the real device-code transport hook for a Config. Reads the endpoint
// origin from cfg (base_url); NEVER hardcodes any endpoint. TLS-guarded like
// HttpClient::get. Tests inject a fake transport instead of this one.
AuthTransport make_http_auth_transport(const Config& cfg);

// Pure SSE-frame parser (Phase STREAM). Feeds a block of received bytes
// (which may contain zero or more complete "data: {json}\n\n" frames plus a
// trailing partial frame) and drives `sink` for every COMPLETE frame it can
// parse, using the config-mapped event field names / type values. Any bytes
// after the last frame boundary are left in `carry` for the next call, so a
// frame split across two network reads is handled correctly.
//
// This is deliberately transport-free + side-effect-free (beyond invoking the
// sink) so it is unit-tested against fixture SSE text with no network. It
// recognizes the generic event kinds from docs/api-parity.md:
//   text -> on_delta(field_event_text)
//   thinking / tool_call / title_update -> on_event(StreamEvent)
//   done -> accumulates the final Message + on_done(...) is the CALLER's job
//           (the parser reports Done via on_event so the caller can finalize).
// A frame with no recognizable type is ignored (forward-compatible).
//
// Returns true if a `done` frame was seen (the stream is complete).
bool parse_sse_chunk(const std::string& bytes, const Config& cfg,
                     const StreamSink& sink, std::string& carry,
                     std::string& assembled);

// Fill in a session row's high-signal attention model (state + tag) from one
// raw session object. Pure, network-free, and unit-tested directly.
//
// Reads the OPTIONAL server-reported state first (cfg.field_attention_state);
// when that is absent, unrecognised, or the backend's "settled" value, it falls
// back to the title-text + generic-field heuristics. See the definition in
// http_client.cpp for why a "done"-style value must NOT be trusted as hanabi's
// Done nudge. Fields already parsed onto `s` (title, status) are used as-is.
void derive_state(SessionSummary& s, const nlohmann::json& e, const Config& cfg);

// Pure LIVE-EVENT frame parser (SSE). Shares parse_sse_chunk's frame-splitting
// discipline (blank-line-delimited "data:" frames, CRLF-safe, carry across
// reads) but reads the LIVE-EVENT vocabulary instead of the reply-stream one:
//   * a top-level {type:"connected",...} frame is IGNORED (stream opened);
//   * every other frame's meaningful kind is event.type (nested under
//     field_events_obj); the pure-telemetry kind event_type_ignore
//     ("context_usage") is IGNORED (fires constantly);
//   * anything else that implies the transcript changed calls sink.on_activity
//     with the kind string (the caller coalesces/debounces + re-fetches).
// Transport-free + side-effect-free (beyond the sink) so it is unit-tested
// against fixture text. Bytes after the last frame boundary stay in `carry`.
void parse_events_frame(const std::string& bytes, const Config& cfg,
                        const EventSink& sink, std::string& carry);

// Pure BLOCK SPLITTER (tool calls). Given one raw message JSON object and the
// config field mapping, produce the ordered sequence of api::Messages it maps
// to: runs of text blocks collapse into a Role::Assistant message; each
// tool_call (+ its matching tool_result by toolCallId) becomes a Role::Tool
// message with subtitle=name, text=command (best-effort from inputs),
// tool_result=output, tool_status=status, tool_duration_ms=completedAt-
// startedAt. A message with no blocks (or only text) yields a single message
// exactly as parse_message did. ORDER is preserved so the transcript reads
// correctly. Pure + unit-tested against a fixture; the mock path never calls
// it (its Tool messages are authored directly).
std::vector<Message> split_message_blocks(const nlohmann::json& e,
                                           const Config& cfg);

}  // namespace api
