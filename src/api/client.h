#pragma once

// Backend-agnostic client interface for Hanabi.
//
// The app talks to conversations exclusively through the `Client` interface.
// Two implementations ship:
//
//   * MockClient  — deterministic in-memory sample data. This is the DEFAULT
//                   and lets the app build and run with zero configuration and
//                   no network access whatsoever.
//
//   * HttpClient  — a thin, fully generic REST adapter. It has NO knowledge of
//                   any specific service baked in: the base URL, auth token,
//                   and the small set of JSON field names it reads are ALL
//                   supplied at runtime via environment variables / a local
//                   config file (see Config below). Nothing about a real
//                   endpoint is compiled into this repository.
//
// Selection is by env var HANABI_BACKEND ("mock" default, or "http").

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "goal_state.h"
#include "halt_state.h"
#include "memory_wire.h"
#include "spaces_wire.h"
#include "companion_wire.h"
#include "folders_wire.h"
#include "pins_wire.h"
#include "link_preview.h"
#include "space_manage.h"
#include "types.h"

namespace api {

// Runtime configuration, populated from the environment. No values are
// hardcoded — an unconfigured http backend simply fails cleanly and the app
// falls back to mock data.
struct Config {
    // "mock" (default) or "http".
    std::string backend = "mock";

    // Generic REST configuration (only used by the http backend).
    // All read from the environment at startup:
    //   HANABI_API_BASE_URL  e.g. https://example.invalid/api
    //   HANABI_TOKEN         opaque bearer token (never logged, never stored)
    //   HANABI_SESSIONS_PATH path for the session list   (default "/sessions")
    //   HANABI_MESSAGES_PATH path template for a transcript, with "{id}"
    //                        (default "/sessions/{id}/messages")
    //   HANABI_CHAT_PATH     path the http adapter POSTs to for BOTH kickoff
    //                        (start a new session) and reply (continue an open
    //                        one). Empty by default, so an unconfigured http
    //                        backend honestly reports it can't send. When set,
    //                        a POST with no session id kicks off (response
    //                        carries a new {id}); a POST with a session id is a
    //                        reply (response carries the assistant message(s)).
    std::string base_url;
    std::string token;
    std::string web_base_url;
    // Where a work-tracker id in a message points. Empty by default and no
    // host is compiled in anywhere: with this unset a "D948120" in a reply
    // stays plain prose rather than becoming a link that opens nothing. Set
    // via config tracker_base_url / env HANABI_TRACKER_BASE_URL.
    std::string tracker_base_url;
    // Where a bare repository path in a markdown image opens. Empty means
    // the chip says it has no address, rather than inventing a code host.
    // Set via config code_base_url / env HANABI_CODE_BASE_URL.
    std::string code_base_url;
    std::string sessions_path = "/sessions";
    std::string messages_path = "/sessions/{id}/messages";
    // Chat/send endpoint. Defaults to "/chat" under the base_url's /api/v1
    // prefix (verified live: POST /api/v1/chat returns 201 and, with a
    // session_id, appends to that thread; a bare origin "//api/chat" is 401).
    // So an http backend can SEND out of the box with just api_base_url+token,
    // no extra config. Override via config chat_path / env HANABI_CHAT_PATH.
    // (Set to "" explicitly to disable send on a backend that has no chat route.)
    std::string chat_path = "/chat";

    // --- Agent steering (Phase STEER) -------------------------------------
    // When a message is sent into a thread whose agent is CURRENTLY RUNNING,
    // it should STEER (interrupt / redirect) the running turn rather than
    // start a fresh one. Steering POSTs to a SEPARATE endpoint from chat_path.
    // FULLY generic + opt-in exactly like chat_path: empty by default so an
    // unconfigured http backend honestly reports supports_steer() == false and
    // the app just sends normally. The path uses the SAME origin-absolute
    // convention as chat_path (a leading "//" skips the base prefix — see
    // resolve_target()), so a local config sets e.g. steer_path="//api/…". The
    // request body reuses the send mapping: { field_session_id, field_prompt }.
    //   HANABI_STEER_PATH   default EMPTY (http steering disabled unless set)
    std::string steer_path;  // empty = http steering disabled (opt-in)

    // --- Memory-light transcript window -----------------------------------
    // Opening a thread fetches only the NEWEST N messages (not the whole
    // transcript) to keep the memory footprint small — you land at the bottom
    // where the newest messages are, and older ones load on demand. N is
    // configurable (HANABI_MESSAGES_WINDOW); the request appends "?limit=N" to
    // messages_path (correctly, whether or not the path already has a query).
    // The backend returns the newest N still ASCENDING (oldest-first within the
    // window) plus a "hasMore" flag when older messages exist, which the
    // adapter parses into Session::has_more_older. 0 => fetch the FULL
    // transcript (no limit) — this is how "load older" is serviced today,
    // since the backend has no working backward cursor yet.
    int messages_window = 40;
    // JSON field on the messages RESPONSE OBJECT that flags older messages
    // exist beyond the window (a wrapped response, not a bare array).
    std::string field_has_more = "hasMore";

    // --- Live events (SSE) ------------------------------------------------
    // A session's live activity stream. GET {events_path} returns
    // text/event-stream and pushes "data: {json}" frames as the session
    // changes. FULLY generic + opt-in exactly like stream_path: empty default
    // => http live-events disabled (the app just doesn't subscribe); the mock
    // is a deterministic no-op. The path templates {id} like messages_path.
    //   HANABI_EVENTS_PATH   default "/sessions/{id}/events"
    // Frame shape (verified live): the FIRST frame is a top-level
    // {type:"connected",...} (ignored — just confirms the stream opened); every
    // subsequent activity frame nests the meaningful kind under an "event"
    // object: {sessionId,event:{type:"<kind>",...},ts}. So the adapter reads
    // field_event_top_type at the top level (only "connected" matters there)
    // and otherwise field_events_obj.field_event_type for the real kind. Pure
    // telemetry kinds (field_events_ignore_type, e.g. "context_usage") are
    // ignored; anything else that implies the transcript changed triggers a
    // debounced re-fetch of the open session's newest-N. All overridable.
    std::string events_path = "/sessions/{id}/events";
    std::string field_events_obj = "event";       // the nested activity object
    std::string field_event_top_type = "type";    // top-level type ("connected")
    std::string event_type_connected = "connected";
    // Telemetry event kinds that fire constantly and must NOT trigger a
    // refetch (comma-free single value; the loader compares against it).
    std::string event_type_ignore = "context_usage";


    // JSON field-name mapping. The adapter reads these keys out of whatever
    // objects the backend returns, so the client can be pointed at different
    // shapes without code changes. Defaults are deliberately generic.
    std::string field_id = "id";
    std::string field_title = "title";
    std::string field_updated_at = "updated_at";
    std::string field_status = "status";
    std::string field_preview = "preview";
    std::string field_messages = "messages";
    std::string field_role = "role";
    std::string field_text = "text";
    std::string field_created_at = "created_at";

    // OPTIONAL server-side attention state (docs/api-parity.md Gap 1). When a
    // backend reports a first-class triage state on the session object, the
    // adapter TRUSTS it instead of guessing from title text. Absent => the
    // client-side heuristics in derive_state() still apply, unchanged.
    //
    // Only the two ACTIONABLE values are named here. A backend's "settled /
    // nothing-known" value (the HTTP backend calls it "done") is deliberately NOT mapped:
    // it is that API's DEFAULT row for every idle session, so treating it as
    // hanabi's Done ("finished since you looked") would flood the Review
    // digest with every calm thread. An unrecognised value falls through to
    // the heuristics, which is the correct conservative behaviour.
    std::string field_attention_state = "attentionState";
    std::string field_attention_needs_user = "needs_user";
    std::string field_attention_running = "running";

    // Some backends put message content in a BLOCKS array (e.g. a transcript
    // where each message has blocks:[{type:"text",content:"..."}]) rather than
    // a flat text field. When field_blocks names a present array, the adapter
    // concatenates the content of every block whose type == field_block_text_type,
    // reading the text from field_block_content. All configurable; when the
    // named blocks array is absent it falls back to the flat field_text.
    std::string field_blocks = "blocks";
    std::string field_block_type = "type";
    std::string field_block_content = "content";
    std::string field_block_text_type = "text";
    // Image-block support (inline agent artifacts): a block whose type ==
    // field_block_image_type carries an image reference in field_block_image_url.
    // Only a LOCAL path / file:// URL is rendered inline (rendering never blocks
    // on the network); a remote http(s) image would need a future download step.
    std::string field_block_image_type = "image";
    std::string field_block_image_url = "url";
    // the HTTP backend's real inline-artifact block type is "show" (an agent-displayed
    // image/media/artifact carrying a url + filename). Treated the same as an
    // image block: a local/file:// url renders inline. Both "image" and "show"
    // blocks are scanned for a renderable local image.
    std::string field_block_show_type = "show";

    // Tool-call / tool-result BLOCK mapping. Real assistant messages carry an
    // interleaved SEQUENCE of blocks (text, tool_call, tool_result, ...); the
    // adapter SPLITS these into ordered api::Messages so the transcript's rich
    // tool-row renderer (which triggers on Role::Tool messages) fires on real
    // data. Verified block shapes (live):
    //   tool_call:   {type:"tool_call",   toolCall:{id,name,inputs,startedAt}}
    //   tool_result: {type:"tool_result", toolResult:{output,status,
    //                                                  toolCallId,completedAt}}
    // All field names overridable so the adapter matches a backend without
    // code changes; nothing endpoint-specific is baked in.
    std::string field_block_tool_call_type = "tool_call";
    std::string field_block_tool_result_type = "tool_result";
    // A "steering" block is the USER's mid-stream interjection into a running
    // agent's turn (it lives inside the assistant message's blocks[], but it is
    // the user's own text). It MUST render as a user message, not assistant
    // text — otherwise the user's words show up as if the assistant wrote them.
    std::string field_block_steering_type = "steering";
    std::string field_tool_call_obj = "toolCall";      // wrapper on a tool_call
    std::string field_tool_result_obj = "toolResult";  // wrapper on a tool_result
    std::string field_tool_name = "name";
    std::string field_tool_inputs = "inputs";
    std::string field_tool_started_at = "startedAt";
    std::string field_tool_id = "id";                  // toolCall.id
    std::string field_tool_output = "output";
    std::string field_tool_status = "status";
    std::string field_tool_result_call_id = "toolCallId";
    std::string field_tool_completed_at = "completedAt";
    // Keys the inputs blob commonly carries, surfaced onto the tool row's
    // command line (best-effort; a totally opaque blob is shown truncated).
    std::string field_tool_input_command = "command";
    std::string field_tool_input_node = "node";

    // Chat/send field mapping (used by the http adapter's send_message). All
    // generic + overridable, exactly like the field_* mapping above.
    //   - The request body sends the prompt under field_prompt and, for a
    //     reply, the target session id under field_session_id.
    //   - The kickoff response is read for a new session id under field_id.
    //   - The reply response yields the assistant message(s): either a single
    //     message object, or an array of them under field_messages. Each is
    //     read with the same field_role / field_text / field_created_at /
    //     field_id / block mapping the transcript reader uses.
    // Chat/send request field names. Verified live against /api/v1/chat: the
    // prompt is "message" and the target thread is "session_id" (snake_case —
    // "sessionId" is IGNORED and a new session is created instead). The reply
    // response echoes {"session_id","url"}.
    std::string field_prompt = "message";
    std::string field_session_id = "session_id";

    // --- Streaming (Phase STREAM) -----------------------------------------
    // Live token-by-token replies over a server-sent-events (SSE) channel. Like
    // every other path here this is FULLY generic + opt-in: the stream path
    // defaults EMPTY (so an http backend honestly reports supports_stream()
    // == false unless configured), and each SSE event field name has a generic
    // default a backend can override, exactly like the field_* mapping above.
    //
    //   HANABI_STREAM_PATH   path the http adapter POSTs to for a STREAMED
    //                        reply; the response is text/event-stream ("data:
    //                        {json}\n\n" frames). Empty by default => http
    //                        streaming disabled (the app uses the synchronous
    //                        send_message path instead). The mock streams with
    //                        NO config at all.
    //
    // Each SSE data frame is a JSON object read with these field names:
    //   field_event_type   the event kind ("text"/"thinking"/"tool_call"/
    //                       "done"/"title_update"); generic values, all
    //                       overridable so the adapter matches a backend's
    //                       naming without code changes.
    //   field_event_text   the text delta carried by a text/thinking event.
    //   field_event_title  the new title carried by a title_update event.
    std::string stream_path;  // empty = http streaming disabled (opt-in)
    std::string field_event_type = "type";
    std::string field_event_text = "text";
    std::string field_event_title = "title";
    // The generic event-type VALUES the adapter recognizes (all overridable).
    std::string event_type_text = "text";
    std::string event_type_thinking = "thinking";
    std::string event_type_tool_call = "tool_call";
    std::string event_type_done = "done";
    std::string event_type_title_update = "title_update";

    // --- User settings / config (feature #4) ------------------------------
    // Read user/account settings from the backend so the app can verify it is
    // set up correctly. FULLY generic + config-driven exactly like every other
    // path: empty default => http settings-read disabled (get_settings() reports
    // it's unsupported). On the real backend the reachable endpoint is GET /whoami,
    // which returns {userId, bankId, counts:{sessions, assets, schedules,
    // authoredSkills}}; the adapter maps those onto UserSettings via the
    // field_settings_* mapping below. A backend with a different shape just
    // overrides the field names — nothing about any endpoint is compiled in.
    //   HANABI_SETTINGS_PATH  default "/whoami" (probed live to be the real
    //                         settings/identity endpoint on the real backend)
    std::string settings_path = "/whoami";
    // WRITE side (settings sync). EMPTY by default => settings-write disabled
    // (update_settings() reports unsupported). This deliberately carries NO
    // real endpoint value — the zero-config default is the in-memory mock. A
    // real backend only activates the write when the user sets this in their
    // LOCAL config (never committed). Mirrors the read settings_path pattern.
    std::string settings_update_path;  // empty = http settings-write disabled
    std::string field_settings_user_id = "userId";
    std::string field_settings_bank_id = "bankId";
    // The nested object carrying the counts, and its member field names.
    std::string field_settings_counts = "counts";
    std::string field_settings_sessions = "sessions";
    std::string field_settings_assets = "assets";
    std::string field_settings_schedules = "schedules";
    std::string field_settings_skills = "authoredSkills";
    // The model's context window, if the backend reports one. Read from the
    // settings payload alongside the counts and shown on the settings screen;
    // the context meter measures against the compaction budget instead
    // (context_budget_tokens below).
    std::string field_settings_context_window = "contextWindowTokens";

    // --- Context meter denominator ----------------------------------------
    // The compaction budget, in tokens, for a backend that does not report one
    // per session. The journal backend sends it on every attach (hello.state.tokens) and
    // that always wins; this is the declared fallback for everything else.
    //
    // ZERO by default and there is no built-in number, which is the point: the
    // mock and any backend without a budget draw no bar at all and show the
    // plain token figure. A meter filled from a constant measures nothing.
    //   HANABI_CONTEXT_BUDGET_TOKENS / config key context_budget_tokens
    int64_t context_budget_tokens = 0;

    // --- Device-code auth (Phase AUTH) ------------------------------------
    // The REAL HTTP CLI device-code flow. NOTHING here names any real HOST:
    // the base URL is user-supplied (base_url / auth_base_url); only the two
    // generic HTTP CLI PATHS are baked as defaults, and every JSON field name
    // is overridable, exactly like the field_* mapping above.
    //
    // The flow (client mints its OWN device code — no client_id/secret):
    //   1. POST {auth_device_path}  body {deviceCode:<UUIDv4>,clientType:"cli"}
    //      -> {userCode:"<short>", authUrl:"<url to open>"}. (empty path = off)
    //   2. User opens authUrl in a browser and approves.
    //   3. GET  {auth_token_path}?<field_poll_query>=<deviceCode>  every 2s
    //      -> {status:"pending"} | {status:"authorized",token:"<bearer>"}.
    //
    //   HANABI_AUTH_DEVICE_PATH  code-request path  (default /api/cli/auth/code)
    //   HANABI_AUTH_TOKEN_PATH   poll path          (default /api/cli/auth/poll)
    //   HANABI_AUTH_BASE_URL     override the auth ORIGIN. The auth paths are
    //                            SIBLINGS of the API (e.g. /api/cli/auth/* is
    //                            NOT under base_url's /api/v1 prefix), so by
    //                            default the auth transport uses base_url's
    //                            scheme+host ORIGIN (dropping any path prefix).
    //                            Set this to point auth at a different origin.
    std::string auth_device_path = "/api/cli/auth/code";  // HTTP CLI default
    std::string auth_token_path = "/api/cli/auth/poll";   // HTTP CLI default
    // Refresh path (POST {refreshToken:<tok>} -> {token:<new bearer>,
    // refreshToken?:<rotated>}). The token is a ~30-day TTL; refresh() lets the
    // app renew it without re-running the whole device-code flow. Empty = off.
    //   HANABI_AUTH_REFRESH_PATH  (default /api/cli/auth/refresh)
    std::string auth_refresh_path = "/api/cli/auth/refresh";
    std::string auth_base_url;     // empty => derive origin from base_url
    std::string auth_client_type = "cli";  // sent as clientType in the body

    // Poll interval in seconds (the real backend wants 2s). Overridable but
    // NOT read from the code response (which carries no interval).
    int64_t auth_poll_interval = 2;
    // How long (seconds) to keep polling before giving up -> Expired. The code
    // response carries no expiry, so this is a client-side ceiling. 0 = never.
    int64_t auth_expires_in = 600;

    // Request field-name mapping (device-code POST body).
    std::string field_device_code = "deviceCode";
    std::string field_client_type = "clientType";
    // Poll query-param name carrying the deviceCode (GET ?code=<deviceCode>).
    std::string field_poll_query = "code";

    // Response field-name mapping for the device-code flow (all overridable).
    std::string field_user_code = "userCode";
    std::string field_auth_url = "authUrl";
    std::string field_auth_status = "status";
    std::string field_token = "token";
    // Refresh-token field: read from the authorize/refresh response AND sent as
    // the body key on a refresh POST. (Both use the same key by convention.)
    std::string field_refresh_token = "refreshToken";
    // The status VALUES the poll response reports (all overridable).
    std::string auth_status_pending = "pending";
    std::string auth_status_authorized = "authorized";

    // Load from environment. Returns a Config with backend defaulted to "mock"
    // when nothing is configured.
    static Config from_env();

    // True when the http backend has the minimum it needs (a base URL).
    bool http_ready() const { return !base_url.empty(); }

    // True when the http backend is configured to send (kickoff + reply): a
    // base URL plus a chat path. When false, an http adapter honestly reports
    // it can't send and the composer stays in its disabled state.
    bool send_ready() const { return !base_url.empty() && !chat_path.empty(); }

    // True when the http backend is configured to STEER a running agent: a
    // base URL plus a steer path. When false, an http adapter reports
    // supports_steer() == false and the loader always sends normally (never
    // routes to steer). Opt-in exactly like send_ready()/stream_ready().
    bool steer_ready() const {
        return !base_url.empty() && !steer_path.empty();
    }

    // True when the http backend is configured to STREAM a reply: a base URL
    // plus a stream path. When false, an http adapter reports supports_stream()
    // == false and the app uses the synchronous send_message path instead. The
    // mock streams unconditionally (no config needed).
    bool stream_ready() const {
        return !base_url.empty() && !stream_path.empty();
    }

    // True when the http backend is configured to SUBSCRIBE to a session's
    // live events over SSE: a base URL plus an events path. When false an http
    // adapter reports supports_events() == false and the app simply never
    // opens a live subscription (transcripts still refresh on open/switch, just
    // not push-live). The mock reports false (its subscribe is a no-op) so the
    // offline demo never touches the network.
    bool events_ready() const {
        return !base_url.empty() && !events_path.empty();
    }

    // True when the http backend is configured to READ user settings: a base
    // URL plus a settings path. When false an http adapter reports
    // supports_settings() == false and get_settings() returns a clean failure
    // (the app just doesn't show backend settings). The mock returns a canned
    // UserSettings unconditionally (zero-config offline default).
    bool settings_ready() const {
        return !base_url.empty() && !settings_path.empty();
    }
    // WRITE side: only ready when a base URL AND a settings_update_path are
    // set. Empty settings_update_path (the default) keeps http writes OFF —
    // local-only persistence still works; nothing is pushed. Mirrors
    // settings_ready() for the read path.
    bool settings_write_ready() const {
        return !base_url.empty() && !settings_update_path.empty();
    }

    // True when the device-code flow has the minimum it needs: a base URL plus
    // both endpoint paths. When false, no auth UI ever appears and the app
    // behaves exactly as before (mock default, or a static HANABI_TOKEN).
    bool auth_ready() const {
        return !base_url.empty() && !auth_device_path.empty() &&
               !auth_token_path.empty();
    }
};

// --- Streaming events (Phase STREAM) --------------------------------------
//
// A live reply arrives as an ordered sequence of typed events. The enum is
// deliberately GENERIC — it mirrors the "stream" row of docs/api-parity.md
// (text / thinking / tool-call / done / title-update) without naming any
// backend-specific kind, so the same UI drives the mock and any real adapter.
enum class StreamEventKind {
    Text,         // an incremental chunk of assistant reply text (payload=text)
    Thinking,     // the agent is reasoning; drives a "thinking…" affordance
    ToolCall,     // a tool/step is running (payload = a short human label)
    Done,         // the reply is complete; on_done() carries the final Message
    TitleUpdate,  // the session title changed (payload = the new title)
    Error,        // the stream failed (payload = a human-readable reason)
    AsksChanged,
    ModelFallback,  // a refusal handoff; payload = the model now answering
    ModelPinned,    // the session's model pin changed; payload = the pin or ""
    HaltChanged,
    // The session's control modes, from its hello or a live change
    // (payload = JSON {"to":[...]} or {"unreadable":true}). State, not a
    // transcript row, and the fact storage and search have to hear first.
    ControlModesChanged,
    // A compaction round is in flight (payload = JSON
    // {"started_at_unix_ms":N,"output_tokens":N}; a missing field is one the
    // wire has not carried yet), and the round finished (payload = JSON
    // {"id":"<the marker row's id>","summary":"..."}; the id is what lets a
    // later refetch find the row the drain landed instead of appending the
    // server's copy). Compacted also ends Compacting.
    Compacting,
    Compacted,
    CompactionRetracted,  // the round ended with no summary (cancel/failure)
    CompactRequested,     // a compaction was QUEUED (payload = json {apply, idempotency_key, seq})
    CompactApplied,       // a queued compaction was taken up at a boundary (payload = json {request})
};

// One streaming event: a kind plus an optional string payload whose meaning
// depends on the kind (see the enum). Kept tiny + copyable.
struct StreamEvent {
    StreamEventKind kind = StreamEventKind::Text;
    std::string payload;  // text delta / label / title / error, per kind.
};

// A small bundle of callbacks the caller (the loader) installs to receive a
// streamed reply. Every callback is optional (a default-constructed
// std::function is simply not invoked) so a caller can subscribe to only what
// it needs. The adapter drives these as the reply arrives:
//   on_delta  — append this text chunk to the in-progress assistant bubble.
//   on_event  — a non-text event (Thinking / ToolCall / TitleUpdate / …).
//   on_done   — the reply is complete; carries the final assembled Message.
//   on_error  — the stream failed; carries a human-readable reason.
enum class UploadPhase {
    Preparing,
    Uploading,
    Processing,
};

struct UploadProgress {
    UploadPhase phase = UploadPhase::Preparing;
    std::string name;
    std::size_t file_index = 0;
    std::size_t file_count = 0;
    std::uint64_t sent_bytes = 0;
    std::uint64_t total_bytes = 0;
};

enum class SendFailureKind {
    Retryable,
    Rejected,
    Unknown,
    Cancelled,
};

struct SendFailure {
    SendFailureKind kind = SendFailureKind::Retryable;
    std::string message;
};

struct StreamSink {
    std::function<void(const std::string& delta)> on_delta;
    std::function<void(const StreamEvent& ev)> on_event;
    std::function<void(const Message& final)> on_done;
    std::function<void(const std::string& error)> on_error;
    std::function<void(const SendFailure& failure)> on_failure;
    std::function<void(const UploadProgress& progress)> on_upload;
    std::function<void(std::uint64_t input_id)> on_accepted;
    std::function<bool()> is_cancelled;

    void emit_delta(const std::string& d) const {
        if (on_delta) on_delta(d);
    }
    void emit_event(const StreamEvent& e) const {
        if (on_event) on_event(e);
    }
    void emit_done(const Message& m) const {
        if (on_done) on_done(m);
    }
    void emit_error(const std::string& e) const {
        if (on_failure) on_failure(SendFailure{SendFailureKind::Retryable, e});
        else if (on_error) on_error(e);
    }
    void emit_failure(SendFailureKind kind, const std::string& message) const {
        if (on_failure) on_failure(SendFailure{kind, message});
        else if (on_error) on_error(message);
    }
    void emit_upload(const UploadProgress& progress) const {
        if (on_upload) on_upload(progress);
    }
    void emit_accepted(std::uint64_t input_id) const {
        if (on_accepted) on_accepted(input_id);
    }
    [[nodiscard]] bool cancelled() const {
        return is_cancelled && is_cancelled();
    }
};

struct CreateOutcome {
    std::string session_id;
    // False when the create leg itself failed and the adapter KNOWS it did.
    // A transport that simply threw returns Result::failure instead, which
    // api/create_outcome.h reads as an unknown fate rather than a refusal --
    // the distinction that decides whether a Retry can be offered.
    bool created = true;
    SendFailure create_failure;
    bool input_accepted = true;
    SendFailure input_failure;
};

// --- Live session events (SSE) --------------------------------------------
//
// A subscription to a session's live activity stream. The caller installs a
// tiny callback that fires (on a WORKER THREAD — never the UI thread) each
// time the backend reports the session changed; the callback must be cheap and
// thread-safe (the loader just flips an atomic "refetch me" flag it polls on
// the UI thread — it never touches the ECS from the callback). The returned
// EventSubscription is an RAII handle: destroying it (or calling stop()) tears
// the worker + socket down. This mirrors the async-fetch pattern — nothing
// blocks the UI thread.
struct EventSink {
    // Called for a meaningful activity event (a new/updated message, a turn, a
    // tool call/result, session_start, or any unrecognized non-telemetry
    // kind). The payload is the raw event-kind string (for logging/debug); the
    // caller does NOT diff it — it just marks "something changed, refetch".
    std::function<void(const std::string& event_kind)> on_activity;
    // Called if the stream fails/closes so the caller can decide to reconnect.
    std::function<void(const std::string& error)> on_error;
    // A terminal answer about this session, rather than transport weather:
    // the server refused the attach and no redial will change that.
    // Separate from on_error because the loader has to show the reason
    // and offer another transcript read, not merely stop claiming the
    // thread is live.
    std::function<void(const std::string& why)> on_refusal;

    void emit_activity(const std::string& k) const {
        if (on_activity) on_activity(k);
    }
    void emit_error(const std::string& e) const {
        if (on_error) on_error(e);
    }
    void emit_refusal(const std::string& why) const {
        if (on_refusal) on_refusal(why);
        else if (on_error) on_error(why);
    }
};

// RAII handle to a live subscription. Abstract so the mock returns a trivial
// no-op handle and the http adapter returns one that owns the worker thread +
// a stop flag. Destroying it stops the subscription (joins the worker).
class EventSubscription {
  public:
    virtual ~EventSubscription() = default;
    // Signal the worker to stop and (for the http impl) join it. Idempotent.
    virtual void stop() = 0;
};

// --- The catalog's live feed ----------------------------------------------
//
// One coalesced batch of catalog pushes, already decoded: the roots that
// changed (with their child counts recomputed by whoever holds the whole
// catalog), the children that changed, and the ids that left. A snapshot
// is the one case where absence means anything -- a server too old to page
// answered the feed's opening ask with the whole catalog -- and it says so,
// because folding a snapshot as a delta would keep every row it dropped.
struct CatalogUpdate {
    bool snapshot = false;
    std::vector<SessionSummary> roots;
    std::vector<SessionSummary> children;
    std::vector<std::string> removed;
};

struct CatalogSink {
    // Worker thread. The loader queues the batch and folds it on its own.
    std::function<void(CatalogUpdate)> on_update;
    // Whether the feed is delivering, which is what turns the catalog poll
    // into a reconcile. A snapshot alone is not live.
    std::function<void(bool)> on_live;
};

// --- Non-activating transcript reads ---------------------------------------
//
// Speculative reads -- warming a thread nobody opened, sweeping words for
// search -- must never attach, because attaching activates a session:
// residency, a lease, a harness rebind, hundreds of times over. A backend
// with a read route that does none of that offers these; the rest say no
// rather than letting a caller reach for get_session().
struct TranscriptTail {
    Session session;
    bool complete = false;  // the tail is the whole conversation
    int http_status = 0;
    bool auth_failure = false;
    bool barren = false;  // the route's own answer that there is nothing
};

struct SearchHarvest {
    std::string text;
    std::uint64_t cursor = 0;
    bool answered = false;  // rows or a moved cursor, not a failure
    bool complete = false;  // the route said nothing follows the cursor
    int http_status = 0;
    bool auth_failure = false;
    bool barren = false;
};

// Abstract data source.
class Client {
  public:
    virtual ~Client() = default;

    // Fetch the list of sessions, newest activity first (adapter/impl sorts).
    virtual Result<std::vector<SessionSummary>> list_sessions() = 0;

    // Fetch a full transcript for one session id.
    virtual Result<Session> get_session(const std::string& id) = 0;

    // MEMORY-LIGHT fetch: only the NEWEST `limit` messages of a session (still
    // ordered oldest-first WITHIN the window). `limit <= 0` means "no limit" =
    // the full transcript, identical to get_session(id). The returned Session
    // sets has_more_older = true when older messages exist beyond the window,
    // so the UI can offer "load older". Default impl ignores the limit and
    // delegates to the full get_session(id), so a backend that hasn't wired
    // windowing still works (it just always loads everything). The http
    // adapter appends "?limit=N"; the mock returns the last N of its messages.
    virtual Result<Session> get_session(const std::string& id, int limit) {
        (void)limit;
        return get_session(id);
    }

    // A RESUME: the caller already holds the transcript up to `since_seq` and
    // wants what arrived after it, however much that is, in `window`-sized
    // pages. The reply overlaps the caller's newest rows on purpose (a result
    // has to find its intent), so it is reconciled onto the transcript rather
    // than installed over it. A backend without seqs answers with the newest
    // window, which reconciles the same way.
    virtual Result<Session> get_session_since(const std::string& id,
                                              std::uint64_t since_seq,
                                              int window) {
        (void)since_seq;
        return get_session(id, window);
    }

    // Kick off a NEW session from a prompt (composer "New task"). Returns the
    // new session id on success. The mock creates an in-memory session; the
    // http adapter POSTs to a configurable path. Default impl reports that the
    // backend doesn't support kickoff, so adapters can opt in incrementally.
    virtual Result<std::string> create_session(const std::string& prompt) {
        (void)prompt;
        return Result<std::string>::failure(
            "this backend does not support creating sessions");
    }

    virtual Result<CreateOutcome> create_with_message(
        const OutgoingMessage& message, const StreamSink& sink) {
        (void)sink;
        if (!message.attachments.empty())
            return Result<CreateOutcome>::failure(
                "this backend does not support attachments");
        // The legacy create has no place for launch tuning. A request that
        // carries some is REFUSED here, before any network, rather than
        // created untuned as if the person had asked for nothing -- the
        // same honesty rule as attachments above. A backend that can carry
        // it overrides this method (the socket client does).
        // A DEFINITE local rejection -- nothing was attempted, so the
        // outcome is known, not unknown: the verdict says "nothing was
        // created, your draft and files are back" and offers a retry,
        // rather than "we never heard whether it was created".
        if (!message.launch.empty()) {
            CreateOutcome refused;
            refused.created = false;
            refused.create_failure.kind = SendFailureKind::Rejected;
            refused.create_failure.message =
                "This backend cannot start a conversation with a chosen "
                "model or effort";
            return Result<CreateOutcome>::success(std::move(refused));
        }
        Result<std::string> created = create_session(message.text);
        if (!created.ok) return Result<CreateOutcome>::failure(created.error);
        CreateOutcome outcome;
        outcome.session_id = std::move(created.value);
        return Result<CreateOutcome>::success(std::move(outcome));
    }

    // The caller's own worker nodes, for picking one before a thread exists.
    virtual Result<std::vector<NodeInfo>> list_nodes() {
        return Result<std::vector<NodeInfo>>::failure(
            "this backend has no worker nodes");
    }

    // Put a node on an existing thread's attached set.
    virtual Result<std::string> attach_node(const std::string& session_id,
                                            const std::string& node_id) {
        (void)session_id;
        (void)node_id;
        return Result<std::string>::failure(
            "this backend does not attach nodes");
    }

    virtual Result<std::string> fork_session(const std::string& session_id) {
        (void) session_id;
        return Result<std::string>::failure(
            "this backend does not support forking sessions");
    }

    virtual Result<std::string> fork_with_prompt(const std::string& session_id,
                                                 const std::string& prompt,
                                                 const std::string& title) {
        (void) session_id;
        (void) prompt;
        (void) title;
        return Result<std::string>::failure(
            "this backend does not support fork-with-prompt");
    }

    virtual Result<CreateOutcome> fork_with_message(
        const std::string& session_id, const OutgoingMessage& message,
        const std::string& title, const StreamSink& sink) {
        (void)sink;
        if (!message.attachments.empty())
            return Result<CreateOutcome>::failure(
                "this backend does not support attachments");
        Result<std::string> created =
            fork_with_prompt(session_id, message.text, title);
        if (!created.ok) return Result<CreateOutcome>::failure(created.error);
        CreateOutcome outcome;
        outcome.session_id = std::move(created.value);
        return Result<CreateOutcome>::success(std::move(outcome));
    }

    virtual bool supports_fork() const { return false; }

    virtual Result<std::vector<SessionSummary>> list_subagents(
        std::size_t limit) {
        (void) limit;
        return Result<std::vector<SessionSummary>>::failure(
            "this backend does not expose child sessions");
    }

    virtual bool supports_subagents() const { return false; }

    // When a session was created, in unix seconds, for the sidebar's
    // Oldest-first order. Its own call because the catalog row does not carry
    // it (the journal backend's `list` reply has no creation time; the reference reads
    // one off a separate catalog walk). The answer never changes, so a caller
    // asks once per session and keeps it.
    virtual bool supports_created_at() const { return false; }
    virtual Result<int64_t> session_created_at(const std::string& id) {
        (void)id;
        return Result<int64_t>::failure("creation time not supported");
    }

    // Continue an OPEN session: send a user prompt into `session_id` and return
    // the assistant reply. Default impl reports the backend doesn't support
    // replies, so adapters opt in incrementally (mirrors create_session). The
    // mock appends a User message + a synthetic Assistant reply and returns the
    // assistant Message; the http adapter POSTs to the configured chat path.
    virtual Result<Message> send_message(const std::string& session_id,
                                         const std::string& prompt) {
        (void)session_id;
        (void)prompt;
        return Result<Message>::failure(
            "this backend does not support replies");
    }

    virtual Result<Message> send_message(const std::string& session_id,
                                         const OutgoingMessage& message) {
        if (!message.attachments.empty())
            return Result<Message>::failure(
                "this backend does not support attachments");
        return send_message(session_id, message.text);
    }

    // STEER a CURRENTLY-RUNNING agent: send a user prompt into `session_id` to
    // interrupt / redirect the in-flight turn (as opposed to send_message,
    // which starts a fresh turn). POSTs to a SEPARATE endpoint from the chat
    // path. Default impl reports the backend doesn't support steering, so
    // adapters opt in incrementally (mirrors send_message). The mock appends a
    // small "(steering) <msg>" acknowledgement so the offline demo still works;
    // the http adapter POSTs to the configured steer path when set.
    virtual Result<Message> steer(const std::string& session_id,
                                  const std::string& prompt) {
        (void)session_id;
        (void)prompt;
        return Result<Message>::failure(
            "this backend does not support steering");
    }

    virtual Result<Message> steer(const std::string& session_id,
                                  const OutgoingMessage& message) {
        if (!message.attachments.empty())
            return Result<Message>::failure(
                "this backend does not support attachments");
        return steer(session_id, message.text);
    }

    // Rename a session. The returned value is the title the SERVER settled on,
    // read back off its durable echo — callers must display THAT, never the
    // requested string, so a refusal or a normalisation is never papered over
    // with a local guess. A failure carries the refusal, for showing the user.
    virtual Result<std::string> rename_session(const std::string& session_id,
                                               const std::string& title) {
        (void)session_id;
        (void)title;
        return Result<std::string>::failure(
            "this backend does not support renaming sessions");
    }

    // Whether this client can rename. Gates the "Rename…" context-menu item, so
    // a backend without the verb never offers an action that cannot work.
    virtual bool supports_rename() const { return false; }

    // Change the SESSION's model / effort mid-session (the journal backend spec 115,
    // `patch_session_options`). The returned value is what the server echoed
    // (`options_changed`, the merged tuning), which callers display -- never
    // the requested value. A failure carries the server's typed refusal:
    // empty patch, unknown effort token, a model the session's harness does
    // not serve, or a concurrent change that won (retry against the new
    // state). Accepted regardless of run state; applies at the session's
    // next boundary.
    // The deployment's model menu (the journal backend's pre-attach `models` control
    // command): the authoritative advertisement of what each harness serves
    // this caller. A blocking round trip -- callers issue it off the frame
    // loop and cache the snapshot; the reference refreshes a menu older than
    // two hours on the next open. A backend without the command fails, and
    // the caller shows the catalog it knows with the fact that the server was
    // not asked -- never an empty list as an authoritative answer.
    // Compact the session's context (the journal backend ClientCmd `compact` on the
    // session sub, spec 155/314): QUEUED at the boundary `apply` names even
    // while the run is busy; no direct acknowledgement -- the receipt is the
    // attach subscription's `compact_requested` (queued), the compacting
    // signal and the durable `compacted`. A success here means SENT and
    // nothing more; the caller reads status from the folds. A backend
    // without the verb says so and sends nothing.
    virtual bool supports_compact() const { return false; }
    virtual Result<std::string> compact_session(const std::string& session_id,
                                                const CompactionRequest& request) {
        (void)session_id;
        (void)request;
        return Result<std::string>::failure("this backend cannot compact a conversation");
    }
    virtual bool supports_model_menu() const { return false; }
    virtual Result<ModelMenu> model_menu() {
        return Result<ModelMenu>::failure("this backend serves no model menu");
    }
    virtual bool supports_session_options() const { return false; }
    virtual Result<SessionOptionsEcho> patch_session_options(
        const std::string& session_id, const SessionOptionsPatch& patch) {
        (void)session_id;
        (void)patch;
        return Result<SessionOptionsEcho>::failure(
            "this backend cannot change a session's model or effort");
    }

    // Stop the running turn WITHOUT a message -- the composer's Stop button
    // (the reference: session.interrupt(), `{"cmd":"interrupt"}` with no text).
    // steer() is interrupt-with-text; this is the bare form. Gated the same
    // way rename is: a backend without the verb never draws a Stop.
    virtual bool supports_interrupt() const { return false; }
    virtual Result<std::string> interrupt_session(const std::string& session_id) {
        (void)session_id;
        return Result<std::string>::failure("this backend cannot stop a run");
    }

    // The server's queue. A backend that holds queued messages itself
    // takes an input at its boundary and answers with the input's id;
    // the composer then has no local list to drain, and another client
    // sees the same rows. Ops are idempotent by input id on the wire, so
    // a target a racing turn already took is a clean no-op there.
    virtual bool supports_server_queue() const { return false; }
    virtual Result<std::uint64_t> send_input(const std::string& session_id,
                                             const OutgoingMessage& message) {
        (void)session_id; (void)message;
        return Result<std::uint64_t>::failure("this backend holds no queue");
    }
    virtual Result<std::string> queue_op(const std::string& session_id,
                                         QueueOpKind op, std::uint64_t input,
                                         const std::string& text = "") {
        (void)session_id; (void)op; (void)input; (void)text;
        return Result<std::string>::failure("this backend holds no queue");
    }
    // The session's own skill catalog, whole. A failure is a catalog
    // nobody vouched for, and the menu offers none of it.
    virtual Result<std::vector<SkillCatalogEntry>> skill_catalog(
        const std::string& session_id) {
        (void)session_id;
        return Result<std::vector<SkillCatalogEntry>>::failure(
            "this backend serves no skill catalog");
    }
    virtual Result<std::string> switch_to_sensitive(const std::string& session_id) {
        (void)session_id;
        return Result<std::string>::failure("this backend cannot switch control modes");
    }
    // Forget the conversation and seed the new life with this message.
    // The transcript stays; only what the model carries starts over.
    virtual Result<std::string> exec_clear(const std::string& session_id,
                                           const OutgoingMessage& message) {
        (void)session_id; (void)message;
        return Result<std::string>::failure("this backend cannot clear a conversation");
    }

    // A goal verb, sent as the exact slash text a reader could type.
    // There is no goal command on the socket, so a backend either
    // carries this text to the server's ingress and answers with the
    // goal the durable echo reported, or it doesn't offer the
    // controls at all. Success never means "sent": it's the echo.
    // A refusal is typed; silence is unconfirmed, and the caller
    // must not retry it blind.
    virtual bool supports_goal_verbs() const { return false; }
    virtual Result<SessionGoal> send_goal_verb(const std::string& session_id,
                                               hanabi::goal::Verb verb) {
        (void)session_id; (void)verb;
        return Result<SessionGoal>::failure(
            "this backend cannot change a goal");
    }

    virtual bool supports_halt() const { return false; }
    virtual hanabi::halt::Outcome set_halt_state(const std::string& session_id,
                                                 hanabi::halt::Intent intent) {
        (void)session_id;
        hanabi::halt::Outcome out;
        out.intent = intent;
        out.status = hanabi::halt::Status::Failed;
        out.detail = "this backend cannot halt or resume a session";
        return out;
    }

    virtual Result<std::string> resolve_ask(const std::string& session_id,
                                            const PendingAsk& ask,
                                            AskAction action,
                                            const AskAnswer& answer) {
        (void)session_id;
        (void)ask;
        (void)action;
        (void)answer;
        return Result<std::string>::failure(
            "this backend does not support answering agent questions");
    }

    virtual bool supports_resolve_ask() const { return false; }

    virtual bool supports_artifacts() const { return false; }
    virtual Result<ArtifactContent> fetch_artifact(const std::string& session_id,
                                                   const ArtifactRef& ref) {
        (void)session_id;
        (void)ref;
        return Result<ArtifactContent>::failure(
            "This backend does not serve artifact bytes.");
    }
    // The whole artifact, streamed to `dest` a chunk at a time. Separate
    // from the preview read on purpose: a download exists exactly for the
    // file too big to preview, so it must not cost its size in memory, and
    // it asks for the latest whole artifact rather than one version's file.
    // A failure leaves no partial file behind. Blocks; run it off the frame.
    virtual Result<std::uint64_t> download_artifact(const std::string& session_id,
                                                     const ArtifactRef& ref,
                                                     const std::string& dest) {
        (void)session_id;
        (void)ref;
        (void)dest;
        return Result<std::uint64_t>::failure(
            "This backend does not serve artifact bytes.");
    }

    // AGENT MEMORY (api/memory_wire.h): the viewer's personal memory files, a
    // folder at a time. Every call blocks; the UI runs them off the frame.
    virtual bool supports_memory() const { return false; }
    virtual Result<memory::Listing> memory_list(const std::string& path) {
        (void)path;
        return Result<memory::Listing>::failure("This backend has no agent memory.");
    }
    virtual Result<memory::Document> memory_read(const std::string& path,
                                                 const std::string& key) {
        (void)path;
        (void)key;
        return Result<memory::Document>::failure("This backend has no agent memory.");
    }
    // `version` "" creates a new file; otherwise it edits exactly that version.
    virtual Result<memory::Document> memory_write(const std::string& path,
                                                  const std::string& key,
                                                  const std::string& content,
                                                  const std::string& version) {
        (void)path;
        (void)key;
        (void)content;
        (void)version;
        return Result<memory::Document>::failure("This backend has no agent memory.");
    }

    // A pin and an archive that reach the SERVER (the reference's
    // SessionOverlayPins and set_archived; Issues iss-xxxx): a pin is the web
    // sidebar's pin -- the session overlay row's isPinned, via the web app's
    // POST /api/session-overlay, never the Inbox star -- and an archive is
    // the session's own archive state, set over an attach with `set_archived`
    // and answered by `archive_result` (the settled state).
    virtual bool supports_overlay_writes() const { return false; }
    virtual Result<bool> set_pinned(const std::string& session_id, bool pinned) {
        (void)session_id;
        (void)pinned;
        return Result<bool>::failure("This backend keeps pins on this Mac only.");
    }
    virtual Result<bool> set_archived(const std::string& session_id, bool archived) {
        (void)session_id;
        (void)archived;
        return Result<bool>::failure("This backend keeps archives on this Mac only.");
    }

    // One call to the web app's own JSON routes (the folder routes in
    // api/folders_wire.h): the HTTP status and body, or why there was no
    // answer at all. Same origin, cookie and CSRF header as the inbox route.
    struct WebReply {
        int status = 0;
        std::string body;
    };
    // One press on an element card. The payload rides as JSON text so this
    // interface stays free of a JSON type; the adapter puts it in the input
    // command's metadata, waits for the durable echo, and answers sent, a
    // refusal, or unconfirmed -- never a guess dressed as success.
    struct ElementEventRequest {
        std::string instance;
        std::string event;
        std::string payload_json = "{}";
        std::uint64_t revision_seen = 0;
        std::string idempotency_key;
    };
    virtual bool supports_element_events() const { return false; }
    virtual Result<std::string> send_element_event(const std::string& session_id,
                                                    const ElementEventRequest& request) {
        (void)session_id;
        (void)request;
        return Result<std::string>::failure("this backend cannot answer element cards");
    }
    virtual bool supports_web_routes() const { return false; }
    virtual Result<WebReply> web_call(const std::string& method, const std::string& path,
                                      const std::string& body) {
        (void)method;
        (void)path;
        (void)body;
        return Result<WebReply>::failure("This backend has no web app.");
    }
    // One first-party picture, capped before it reaches memory and never
    // following a redirect with the credential attached.
    virtual std::string file_image_path() const { return "/api/tracker-file-image"; }
    virtual Result<WebReply> fetch_web_image(const std::string& path) {
        (void)path;
        return Result<WebReply>::failure("This backend serves no pictures.");
    }

    // Move a thread into a Space, or out of every Space (empty
    // `space_id`): the reference's refile (spec 573), over an attach with
    // `refile`, settled by the DURABLE `container_changed` frame after the
    // attach boundary whose container matches exactly. Owner only,
    // server-side.
    virtual bool supports_refile() const { return false; }
    virtual Result<bool> refile_session(const std::string& session_id,
                                        const std::string& space_id) {
        (void)session_id;
        (void)space_id;
        return Result<bool>::failure("This backend cannot move threads between Spaces.");
    }

    // One read of the web app's /api/graphql (api/companion_wire.h builds the
    // bodies): the GraphQL `data` object, or why not.
    virtual bool supports_graphql() const { return false; }
    virtual Result<nlohmann::json> graphql(const std::string& body) {
        (void)body;
        return Result<nlohmann::json>::failure("This backend has no GraphQL route.");
    }

    // One /api/graphql call whose answer is ONE field's object (a mutation's
    // payload, a read's root): the object, or why not -- a refusal arrives as
    // "no data.<field> (<the server's words>)" (api/space_manage.h reads it).
    virtual Result<nlohmann::json> graphql_field(const std::string& body, const char* field) {
        (void)body;
        (void)field;
        return Result<nlohmann::json>::failure("This backend has no GraphQL route.");
    }

    // A person's profile photo, as a local image file (api/space_manage.h):
    // the path, or a failure -- "no picture" for a person who has none (a
    // monogram is the right drawing), anything else a fault to log.
    // `cacheDir` is where kept photos live (the caller's disk cache root).
    virtual Result<std::string> fetch_person_photo(const std::string& person_id, const std::string& cacheDir) {
        (void)person_id;
        (void)cacheDir;
        return Result<std::string>::failure("This backend has no photos.");
    }

    // A diff, task or issue named in a message, as a card (api/link_preview.h):
    // the card (nullopt = this viewer gets none -- a result, not an error)
    // and the server's freshness in *ttl. Failure = could not ask.
    virtual bool supports_link_previews() const { return false; }
    virtual Result<std::optional<link_preview::Card>> fetch_link_preview(const link_preview::Ref& r,
                                                                         int* ttl) {
        (void)r;
        (void)ttl;
        return Result<std::optional<link_preview::Card>>::failure("This backend has no link previews.");
    }

    // The viewer's the server Spaces (api/spaces_wire.h), for the @ picker.
    virtual bool supports_spaces() const { return false; }
    virtual Result<std::vector<spaces::Space>> list_spaces() {
        return Result<std::vector<spaces::Space>>::failure("This backend has no Spaces.");
    }

    virtual bool supports_inbox_state() const { return false; }
    virtual Result<InboxStateRead> read_inbox_state() {
        return Result<InboxStateRead>::failure("This backend has no inbox state.");
    }
    virtual Result<InboxStateWrite> write_read(const std::string& session_id) {
        (void)session_id;
        return Result<InboxStateWrite>::failure("read state is not synced on this backend");
    }
    virtual Result<InboxStateWrite> write_unread(const std::string& session_id) {
        (void)session_id;
        return Result<InboxStateWrite>::failure("read state is not synced on this backend");
    }
    virtual Result<InboxStateWrite> write_snooze(const std::string& session_id,
                                                 std::optional<int64_t> snoozed_until_sec) {
        (void)session_id;
        (void)snoozed_until_sec;
        return Result<InboxStateWrite>::failure("This backend has no inbox state.");
    }

    // Whether this client can send (kickoff + reply). The composer uses this to
    // decide between an enabled Send and the honest disabled caption. The mock
    // supports send; the http adapter supports it only when a chat path is
    // configured. Default false so a backend that hasn't wired send stays
    // honestly disabled.
    virtual bool supports_send() const { return false; }

    virtual bool supports_attachments() const { return false; }

    // Whether this client can STEER a currently-running agent (Phase STEER).
    // The http adapter does only when a steer path is configured; the mock
    // supports it unconditionally (offline demo). Default false so a backend
    // that hasn't wired steering never routes there — the loader falls back to
    // a normal send. The loader gates the steer-vs-send decision on this.
    virtual bool supports_steer() const { return false; }

    // Whether this client can STREAM a reply token-by-token (Phase STREAM).
    // The mock DOES (its whole reason for being is the offline demo story); the
    // http adapter does only when a stream path is configured. Default false so
    // a backend that hasn't wired streaming stays on the synchronous path.
    virtual bool supports_stream() const { return false; }

    // Whether this client can SUBSCRIBE to a session's live events over SSE.
    // The http adapter does only when an events path is configured; the mock
    // reports false (its subscribe is a no-op that keeps the offline demo
    // deterministic + network-free). Default false so a backend that hasn't
    // wired live events simply never subscribes.
    virtual bool supports_events() const { return false; }

    // Whether this client can READ user settings/config from the backend
    // (feature #4). The http adapter does only when a settings path is
    // configured; the mock returns true (it serves a canned object offline).
    // Default false so a backend that hasn't wired settings stays honest.
    virtual bool supports_settings() const { return false; }

    // Fetch user/account settings so the app can verify it is set up correctly.
    // The http adapter GETs the configured settings_path (e.g. /whoami) and
    // maps the response onto UserSettings; the mock returns a deterministic
    // canned object. Default impl reports the backend doesn't support it, so
    // adapters opt in incrementally (mirrors create_session/send_message).
    virtual Result<UserSettings> get_settings() {
        return Result<UserSettings>::failure(
            "this backend does not support reading settings");
    }

    // Whether this client can WRITE user settings back to the backend so the
    // web app matches local. The http adapter does only when a
    // settings_update_path is configured (empty by default => off); the mock
    // returns true (it stores in memory offline). Default false so a backend
    // that hasn't wired the write path stays honest and local-only still works.
    virtual bool supports_settings_write() const { return false; }

    // Push local user settings to the backend (best-effort, called off the UI
    // thread by the loader when a preference changes). Returns true on a
    // successful push. The http adapter PUTs the configured settings_update_path
    // ONLY when settings_write_ready(); the mock accepts + stores in memory.
    // Default impl is a no-op returning false so local-only persistence still
    // works with zero config and no error is surfaced.
    virtual bool update_settings(const UserSettings& s) {
        (void)s;
        return false;
    }

    // Open a live subscription to `session_id`'s events. The sink's callbacks
    // fire on a WORKER THREAD as activity arrives (the caller must keep them
    // cheap + thread-safe — the loader just flips a poll flag). Returns an RAII
    // handle whose destruction (or stop()) tears the subscription down; NEVER
    // returns null. Default impl: a no-op subscription (nothing ever fires) so
    // a backend without live events is safe to call. The http adapter runs the
    // real text/event-stream read on a std::thread and coalesces frames into
    // on_activity; the mock returns the same no-op handle.
    virtual std::unique_ptr<EventSubscription> subscribe_events(
        const std::string& session_id, EventSink sink) {
        (void)session_id;
        (void)sink;
        // A trivial no-op handle: nothing to stop, nothing ever fires.
        struct NoopSub : EventSubscription {
            void stop() override {}
        };
        return std::make_unique<NoopSub>();
    }

    // The catalog's live feed, when the backend pushes one. The handle's
    // lifetime is the subscription's; the loader starts it while the app is
    // active and stops it on resign, because a hidden hour of deltas for
    // every running conversation is more traffic than the poll it sits in
    // front of. Default: no feed, and the poll is the whole story.
    virtual bool supports_catalog_feed() const { return false; }
    virtual std::unique_ptr<EventSubscription> subscribe_catalog(CatalogSink sink) {
        (void)sink;
        struct NoopSub : EventSubscription {
            void stop() override {}
        };
        return std::make_unique<NoopSub>();
    }

    // Conversations whose local store file moved outside this client
    // since the catalog last read it or the client last wrote it -- a
    // bridge importing history in the background, say. Ids, not rows:
    // the loader refetches the ones a reader can see and asks for one
    // catalog read for the rest. Answering consumes the news, so a change
    // whose catalog read then fails waits for the ordinary poll rather
    // than hammering a backend that's down once a second. The call stats
    // a directory; it never reads a transcript, because the loader makes
    // it on the frame thread once a second. Empty for every client whose
    // conversations don't live in files.
    virtual std::vector<std::string> local_store_changes() { return {}; }

    // How often the catalog is re-read with no feed delivering, and with
    // one. Zero means this backend wants no periodic poll at all (the mock
    // is static; a timer against it would only move fixtures).
    virtual double catalog_poll_seconds() const { return 0; }
    virtual double catalog_reconcile_seconds() const { return catalog_poll_seconds(); }

    // Whether the reader has the app in front. Whole catalog walks are
    // timed by presence, not by the wall clock alone.
    virtual void note_app_active(bool active) { (void)active; }

    // Non-activating reads (see TranscriptTail). `read_transcript_tail`
    // keeps the newest `limit` durable events; `read_search_text` pages
    // forward from `after`, at most `max_events`, keeping only words.
    virtual bool supports_transcript_reads() const { return false; }
    virtual Result<TranscriptTail> read_transcript_tail(const std::string& id,
                                                        int limit) {
        (void)id; (void)limit;
        return Result<TranscriptTail>::failure("no non-activating read route");
    }
    virtual Result<SearchHarvest> read_search_text(const std::string& id,
                                                   std::uint64_t after,
                                                   int max_events) {
        (void)id; (void)after; (void)max_events;
        return Result<SearchHarvest>::failure("no non-activating read route");
    }
    // Drop the cached credential so the next read mints a fresh one. One
    // re-mint a backfill round, never one a session.
    virtual void refresh_credential() {}

    // Continue an OPEN session, delivering the assistant reply INCREMENTALLY
    // through `sink`. Mirrors send_message but reports chunks as they arrive
    // (on_delta), non-text events (on_event), and a final assembled Message
    // (on_done) — or a failure (on_error).
    //
    // DEFAULT IMPL — a graceful fallback so a NON-streaming adapter still works
    // through this path: run the synchronous send_message() and, on success,
    // hand the whole reply to on_done() as a single (implicit) delta + done; on
    // failure call on_error(). This means the loader can always call
    // send_message_streaming() and get correct behavior regardless of whether
    // the backend truly streams — supports_stream() only decides whether the
    // reply arrives in pieces or all at once.
    virtual void send_message_streaming(const std::string& session_id,
                                        const std::string& prompt,
                                        const StreamSink& sink) {
        Result<Message> r = send_message(session_id, prompt);
        if (!r.ok) {
            sink.emit_error(r.error);
            return;
        }
        // Non-streaming backend: deliver the full text as one delta, then done.
        sink.emit_delta(r.value.text);
        sink.emit_done(r.value);
    }

    virtual void send_message_streaming(const std::string& session_id,
                                        const OutgoingMessage& message,
                                        const StreamSink& sink) {
        Result<Message> r = message.interrupt()
                                ? steer(session_id, message)
                                : send_message(session_id, message);
        if (!r.ok) {
            sink.emit_error(r.error);
            return;
        }
        sink.emit_delta(r.value.text);
        sink.emit_done(r.value);
    }

    // Whose capabilities a conversation answers to. One client usually
    // serves the whole catalog, so the answer is itself. The chat
    // provider router (api/chat_providers.h) serves two kinds of
    // conversation from one catalog, and a capability read off the
    // router alone would describe the primary backend: a server queue
    // a provider chat doesn't have, attachments it can't take, a steer
    // verb that would swallow its send. Anything that asks about ONE
    // conversation asks client_for(id); global questions (settings,
    // Spaces, the catalog feed, poll timing) stay on the client itself.
    virtual const Client* client_for(std::string_view id) const {
        (void)id;
        return this;
    }

    // Native chats with a configured chat provider. Only the router has
    // providers; every other client says so rather than inventing one.
    // Creating answers with the catalog row, because the sidebar needs
    // the row in the same frame the tab opens, not a poll later.
    virtual Result<SessionSummary> create_provider_chat(const std::string& provider) {
        (void)provider;
        return Result<SessionSummary>::failure(
            "no chat provider is configured");
    }
    // Delete one provider chat from this Mac. There is no server copy to
    // argue with, so this is the whole deletion.
    virtual Result<std::string> delete_provider_chat(const std::string& id) {
        (void)id;
        return Result<std::string>::failure(
            "that conversation doesn't belong to a chat provider");
    }
    // The models a provider chat's picker may offer right now: what the
    // server listed, once it has answered, and the configured models
    // until then. Cheap enough for a frame, because discovery runs off
    // it and lands in a cache.
    virtual std::vector<std::string> provider_chat_models(const std::string& id) {
        (void)id;
        return {};
    }

    // Human-readable label for the active backend (for the status bar).
    virtual std::string backend_label() const = 0;
};

// Factory: builds the client selected by `cfg`. Falls back to the mock client
// if the http backend is requested but not configured.
std::unique_ptr<Client> make_client(const Config& cfg);

}  // namespace api
