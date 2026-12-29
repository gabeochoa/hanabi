#pragma once

// api::Client over the journal server.
//
// The transport is one WebSocket speaking a keyed-fold protocol, which is a
// different shape from the REST+SSE the Config field-mapping was built for —
// so this is a sibling adapter rather than another set of config values. See
// ws_socket.h for the socket and journal_auth.h for the credential.
//
// The adapter implements catalog, transcript, turn, rename, and native fork
// control commands. Unsupported lifecycle operations stay on Client defaults.
//
// THREE SOCKET LIFETIMES. A catalog poll dials, walks its pages and hangs
// up, the way the reference's poll does. One control connection stays open
// for the catalog's pushes while the app is active. And one held socket per
// admitted open session takes that session's live frames, redialling inside
// a bounded budget. Commands still dial their own short-lived connection:
// the server allows one attached session a socket, and routing every verb
// down the held one is a correlation rewrite this lane does not pretend to
// have done (docs/perf/CATALOG.md says exactly where the line sits).

#include <map>
#include <memory>
#include <map>
#include <chrono>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "client.h"
#include "cold_catalog.h"
#include "elicitation.h"
#include "journal_auth.h"
#include "inbox_state_wire.h"
#include "fleet_catalog.h"

namespace api {

class JournalClient : public Client {
   public:
    explicit JournalClient(journal::AuthConfig cfg);
    JournalClient(journal::AuthConfig cfg, journal::Token token);
    ~JournalClient() override;

    Result<std::vector<SessionSummary>> list_sessions() override;

    Result<Session> get_session(const std::string& id) override;
    Result<Session> get_session(const std::string& id, int limit) override;
    Result<Session> get_session_since(const std::string& id,
                                      std::uint64_t since_seq,
                                      int window) override;

    // Sending is real; steering maps onto the same command with apply set to
    // interrupt. Streaming is how this protocol natively delivers a reply, so
    // the loader is pointed at that path rather than the blocking one.
    bool supports_send() const override { return ready(); }
    bool supports_steer() const override { return ready(); }
    bool supports_stream() const override { return ready(); }
    bool supports_attachments() const override { return ready(); }
    Result<CreateOutcome> create_with_message(
        const OutgoingMessage& message, const StreamSink& sink) override;

    // rename_v1 is announced on attach, so the capability question is settled
    // per session rather than per client: this says the verb exists, and
    // rename_session re-checks the hello it actually got before sending.
    bool supports_rename() const override { return ready(); }
    bool supports_interrupt() const override { return ready(); }
    bool supports_goal_verbs() const override { return ready(); }
    Result<SessionGoal> send_goal_verb(const std::string& session_id,
                                       hanabi::goal::Verb verb) override;
    bool supports_halt() const override { return ready(); }
    hanabi::halt::Outcome set_halt_state(const std::string& session_id,
                                         hanabi::halt::Intent intent) override;
    Result<std::string> interrupt_session(const std::string& session_id) override;
    bool supports_server_queue() const override { return ready(); }
    Result<std::uint64_t> send_input(const std::string& session_id,
                                     const OutgoingMessage& message) override;
    Result<std::string> queue_op(const std::string& session_id, QueueOpKind op,
                                 std::uint64_t input,
                                 const std::string& text = "") override;
    Result<std::vector<SkillCatalogEntry>> skill_catalog(
        const std::string& session_id) override;
    Result<std::string> switch_to_sensitive(const std::string& session_id) override;
    Result<std::string> exec_clear(const std::string& session_id,
                                   const OutgoingMessage& message) override;
    Result<std::string> rename_session(const std::string& session_id,
                                       const std::string& title) override;

    // spec 115 `patch_session_options`, over a fresh attach like rename: the
    // attach snapshot is `hello.state` (not a frame), so the first
    // `options_changed` FRAME after our send is post-send by construction;
    // it settles the one ask this connection has outstanding -- the
    // reference's rule too (an options_changed settles the oldest
    // outstanding patch; the protocol carries no request id) -- and the
    // echoed merged options, not the requested value, are what we return.
    // A typed `error` frame is the refusal.
    bool supports_session_options() const override { return ready(); }
    bool supports_compact() const override { return ready(); }
    Result<std::string> compact_session(const std::string& session_id,
                                        const CompactionRequest& request) override;
    bool supports_model_menu() const override { return ready(); }
    Result<ModelMenu> model_menu() override;
    Result<SessionOptionsEcho> patch_session_options(
        const std::string& session_id, const SessionOptionsPatch& patch) override;

    Result<std::vector<NodeInfo>> list_nodes() override;
    Result<std::string> attach_node(const std::string& session_id,
                                    const std::string& node_id) override;

    bool supports_artifacts() const override { return ready(); }
    Result<ArtifactContent> fetch_artifact(const std::string& session_id,
                                           const ArtifactRef& ref) override;
    Result<std::uint64_t> download_artifact(const std::string& session_id,
                                            const ArtifactRef& ref,
                                            const std::string& dest) override;
    bool supports_resolve_ask() const override { return ready(); }
    Result<std::string> resolve_ask(const std::string& session_id,
                                    const PendingAsk& ask, AskAction action,
                                    const AskAnswer& answer) override;

    bool supports_fork() const override { return ready(); }
    Result<std::string> fork_session(const std::string& session_id) override;
    Result<std::string> fork_with_prompt(const std::string& session_id,
                                         const std::string& prompt,
                                         const std::string& title) override;
    Result<CreateOutcome> fork_with_message(
        const std::string& session_id, const OutgoingMessage& message,
        const std::string& title, const StreamSink& sink) override;

    bool supports_subagents() const override { return ready(); }
    Result<std::vector<SessionSummary>> list_subagents(
        std::size_t limit) override;

    bool supports_created_at() const override { return ready(); }
    Result<int64_t> session_created_at(const std::string& id) override;

    void send_message_streaming(const std::string& session_id,
                                const std::string& prompt,
                                const StreamSink& sink) override;
    void send_message_streaming(const std::string& session_id,
                                const OutgoingMessage& message,
                                const StreamSink& sink) override;
    Result<Message> send_message(const std::string& session_id,
                                 const std::string& prompt) override;
    Result<Message> send_message(const std::string& session_id,
                                 const OutgoingMessage& message) override;
    Result<Message> steer(const std::string& session_id,
                          const std::string& prompt) override;
    Result<Message> steer(const std::string& session_id,
                          const OutgoingMessage& message) override;

    // Liveness. The session socket feeds the loader's subscription pool --
    // the pool, its shown debounce and its hidden catch-up already existed
    // for the other backend, and nothing fed them here, so a thread someone
    // else was driving simply did not move. The catalog feed is the second
    // channel, never a replacement for the poll: a silent feed and a fleet
    // that has not changed are the same bytes.
    bool supports_events() const override { return ready(); }
    std::unique_ptr<EventSubscription> subscribe_events(
        const std::string& session_id, EventSink sink) override;
    bool supports_catalog_feed() const override { return ready(); }
    std::unique_ptr<EventSubscription> subscribe_catalog(
        CatalogSink sink) override;
    double catalog_poll_seconds() const override {
        return ready() ? fleet::kPollSecs : 0;
    }
    double catalog_reconcile_seconds() const override {
        return ready() ? fleet::kReconcileSecs : 0;
    }
    void note_app_active(bool active) override;

    bool supports_transcript_reads() const override { return ready(); }
    Result<TranscriptTail> read_transcript_tail(const std::string& id,
                                                int limit) override;
    Result<SearchHarvest> read_search_text(const std::string& id,
                                           std::uint64_t after,
                                           int max_events) override;
    void refresh_credential() override { auth_.invalidate(); }

    // What the last catalog walk cost, for tests and the perf probe: pages,
    // rows on the wire, rows actually decoded, and how the read covered it.
    struct CatalogCost {
        std::size_t pages = 0;
        std::size_t wire_rows = 0;
        std::size_t decoded = 0;
        std::size_t held = 0;
        fleet::Coverage coverage = fleet::Coverage::Partial;
        bool list_fallback = false;
    };
    CatalogCost catalog_cost() const;

    std::string backend_label() const override;

    // True when the HANABI_JOURNAL_* environment names a reachable configuration.
    // make_client checks this before choosing us over the mock.
    [[nodiscard]] bool ready() const { return auth_.config().configured(); }

    bool supports_inbox_state() const override {
        return ready() && auth_.config().web_configured();
    }
    Result<InboxStateRead> read_inbox_state() override;
    Result<InboxStateWrite> write_read(const std::string& session_id) override;
    Result<InboxStateWrite> write_unread(const std::string& session_id) override;
    Result<InboxStateWrite> post_inbox_patch(const std::string& session_id,
                                             const inbox_state::Patch& patch, const char* what);
    Result<InboxStateWrite> write_snooze(const std::string& session_id,
                                         std::optional<int64_t> snoozed_until_sec) override;
    void seed_web_token(journal::Token token);

    // Agent memory rides the web app's GraphQL route on the same web
    // credential as the inbox state.
    bool supports_memory() const override { return supports_inbox_state(); }
    bool supports_spaces() const override { return supports_inbox_state(); }
    bool supports_graphql() const override { return supports_inbox_state(); }
    bool supports_overlay_writes() const override { return supports_inbox_state(); }
    Result<bool> set_pinned(const std::string& session_id, bool pinned) override;
    Result<bool> set_archived(const std::string& session_id, bool archived) override;
    bool supports_refile() const override { return supports_inbox_state(); }
    bool supports_web_routes() const override { return supports_inbox_state(); }
    Result<WebReply> web_call(const std::string& method, const std::string& path,
                              const std::string& body) override;
    std::string file_image_path() const override { return web_auth_.config().file_image_path; }
    Result<WebReply> fetch_web_image(const std::string& path) override;
    bool supports_element_events() const override { return ready(); }
    Result<std::string> send_element_event(const std::string& session_id,
                                           const ElementEventRequest& request) override;
    Result<bool> refile_session(const std::string& session_id,
                                const std::string& space_id) override;
    Result<nlohmann::json> graphql(const std::string& body) override;
    bool supports_link_previews() const override { return supports_graphql(); }
    Result<nlohmann::json> graphql_field(const std::string& body, const char* field) override;
    Result<std::string> fetch_person_photo(const std::string& person_id, const std::string& cacheDir) override;
    Result<std::optional<link_preview::Card>> fetch_link_preview(const link_preview::Ref& r,
                                                                 int* ttl) override;
    Result<std::vector<spaces::Space>> list_spaces() override;
    Result<memory::Listing> memory_list(const std::string& path) override;
    Result<memory::Document> memory_read(const std::string& path,
                                         const std::string& key) override;
    Result<memory::Document> memory_write(const std::string& path, const std::string& key,
                                          const std::string& content,
                                          const std::string& version) override;

   private:
    // One POST to the web app's /api/graphql, opened down to `field`.
    bool memory_post(const std::string& body, const char* field, nlohmann::json* out,
                     std::string* error);
    // One artifact read with the given credential (fetch_artifact retries a
    // refused one once through this).
    Result<ArtifactContent> fetch_artifact_with(const std::string& session_id,
                                                const ArtifactRef& ref,
                                                const std::string& tokenValue);
    // One content GET, its body handed to `sink` a chunk at a time and its
    // headers left in the outs. `whole` asks for the latest whole artifact,
    // which is what a download means; otherwise the version and file the
    // row names. The sink stopping the read is not a failure -- a preview
    // that reached its cap has what it came for. False only when nothing
    // answered at all.
    bool artifact_get(const std::string& session_id, const ArtifactRef& ref,
                      const std::string& tokenValue, bool whole,
                      const std::function<bool(const char*, std::size_t)>& sink,
                      int* status, std::string* media_type, std::string* file_name,
                      std::uint64_t* total_bytes);
    // One request/reply over a short-lived socket on the control channel.
    // Returns the decoded `msg` object as raw JSON text, or empty with *error.
    std::string round_trip(const std::string& payload_json,
                           const std::string& expect_type, std::string* error,
                           int timeout_secs = 30);

    // attach, then input, then read the turn out as it arrives. `apply` is
    // required on the wire -- there is no server-side default.
    void run_turn(const std::string& session_id,
                  const OutgoingMessage& message,
                  const std::string& apply, const StreamSink& sink);

    struct MessagePost {
        bool accepted = false;
        std::uint64_t input_id = 0;
        SendFailure failure;
    };
    MessagePost post_message(const std::string& session_id,
                             const OutgoingMessage& message,
                             const std::string& apply,
                             const StreamSink& sink);

    // attach + page on ONE socket: attach binds the principal for the
    // subscription and page inherits it, so splitting them would re-attach for
    // nothing. Fills `out` and returns the hello `msg` JSON, or empty + *error.
    bool read_pending_asks(const std::string& id,
                           std::vector<PendingAsk>* out);

    void resolve_child_questions(std::vector<PendingAsk>& asks);

    void forget_child_questions(const std::vector<PendingAsk>& live);

    std::mutex childQuestionsMu_;
    std::map<std::pair<std::string, std::uint64_t>, std::vector<AskQuestion>>
        childQuestions_;
    std::map<std::string, std::chrono::steady_clock::time_point>
        childProbeFailed_;
    std::map<std::pair<std::string, std::uint64_t>, std::uint64_t>
        childCauses_;

    std::string attach_and_page(const std::string& id, int limit, Session* out,
                                std::string* error, bool* refused = nullptr,
                                std::uint64_t since_seq = 0);

    // The decoded catalog this client holds, roots and children together,
    // because the two asks that used to fetch it twice now share one walk.
    // Shared, since the feed's thread folds pushes into it while a poll
    // walks, and a subscription may outlive a stop by a moment.
    struct Catalog {
        mutable std::mutex mu;
        // The whole catalog in a mapped file (cold_catalog.h), with
        // deltas and head walks in its small in-memory overlay. The app
        // holds the hot summaries it draws; this copy exists so a head
        // poll can answer for rows beyond the head, and at live scale
        // an in-memory packed copy was still most of a hundred megabytes
        // of map nodes, packed strings and duplicated ids.
        ColdCatalog rows;
        // Rows a delta or a head walk moved, newest first. Everything
        // else keeps the file's own catalog order, so the order costs
        // the rows that moved rather than the catalog.
        std::vector<std::string> front;
        std::uint64_t base_revision = 0;
        std::unordered_map<std::string, std::pair<int, int>> child_tally;  // parent -> total, running
        std::optional<double> whole_at;
        double whole_presence = 0;
        fleet::Presence presence;
        fleet::AskBreaker breaker;
        bool feed_live = false;
        bool has_read = false;
        double last_read = 0;
        CatalogCost cost;
        std::uint64_t revision = 0;
        // Ids a push removed, by revision: a walk that began before the
        // removal must not resurrect the row it had already read.
        std::unordered_map<std::string, std::uint64_t> removed_at;
    };
    std::shared_ptr<Catalog> catalog_ = std::make_shared<Catalog>();
    std::mutex catalog_read_mu_;  // one walk at a time, whoever asked
    Result<bool> refresh_catalog();
    static SessionSummary catalog_summary(const Catalog& c,
                                          const ColdCatalog::Entry& row);
    static void rebuild_child_tally(Catalog& c);
    // One batch of pushes folded into the held catalog, answering what the
    // loader must redraw. A snapshot replaces; a delta never reads absence.
    static CatalogUpdate fold_catalog_delta(Catalog& c, fleet::DeltaBatch batch,
                                            bool snapshot);
    // One paged control ask on a fresh socket, pages and all. `fleet`
    // closes its window on the first page; the list fallback never sends
    // one, because a cursor ask never streams either way.
    Result<fleet::Walk> walk_control(
        const char* cmd, const char* expect, const fleet::HeldLookup& held,
        bool by_recency,
        const std::function<void(std::vector<nlohmann::json>, std::optional<std::int64_t>)>& sink);

    journal::TokenCache auth_;
    journal::TokenCache web_auth_;
};

namespace journal {

// The `sessions` reply body -> SessionSummary rows, newest first.
//
// Split out of the client because it is the half worth testing and the only
// half that needs no proxy, no credential and no socket: hand it a captured
// reply and assert the mapping. Real payloads carry nulls where the schema
// suggests strings, which is exactly the kind of thing a fixture pins down.
//
// Returns empty for anything it cannot read; never throws.
std::vector<SessionSummary> parse_sessions_reply(const std::string& msg_json);
std::vector<SessionSummary> parse_subagents_reply(const std::string& msg_json,
                                                  std::size_t limit);
// One fleet/list row -> a summary, and the events route's own shapes.
// Exposed because these are the halves a test can drive with no socket.
SessionSummary summary_from_wire_row(const nlohmann::json& row);
std::string events_path(const std::string& id, std::uint64_t cursor, int limit);
struct EventsPage {
    std::vector<nlohmann::json> events;
    std::uint64_t next_cursor = 0;
    bool has_more = false;
};
EventsPage events_page_from_reply(const nlohmann::json& reply,
                                  std::uint64_t cursor, int limit);
std::vector<std::string> searchable_lines(const std::vector<nlohmann::json>& rows);
std::string fork_command_json(const std::string& source_session_id);
std::string fork_with_prompt_command_json(const std::string& source_session_id,
                                          const std::string& prompt,
                                          const std::string& title);
Result<std::string> message_request_json(const OutgoingMessage& message,
                                         const std::string& apply);
Result<std::uint64_t> parse_message_response(const std::string& body);
// `code` and `app_id_state` are the refusal's response headers, when the
// transport kept them: they turn an allowlist refusal into the blocker it
// actually is instead of the body's one sentence for three causes.
SendFailure message_http_failure(int status, const std::string& body,
                                 const std::string& code = {},
                                 const std::string& app_id_state = {});
std::string parse_created_session_id(const std::string& msg_json);
// The `nodes` reply -> the roster, newest announce first.
std::vector<NodeInfo> parse_nodes_reply(const std::string& msg_json);
// The `models` reply: harnesses -> models (key, friendly_name, default,
// effort {default, supported}). Rows without a key are dropped.
ModelMenu parse_models_reply(const std::string& msg_json);
// hello.state.attached_nodes -> Session::attached_nodes.
void parse_attached_nodes(const std::string& hello_json, Session& out);
// The create command a new thread sends, with its node clause when one was
// picked.
std::string create_command_json(const std::string& title,
                                const std::string& node_id,
                                const LaunchTuning& launch = {});
bool hello_has_capability(const std::string& hello_json,
                          const std::string& capability);

// A `page` reply's frames -> transcript messages, oldest first.
//
// This is the keyed fold, and the reason it is not a message list: the wire
// carries EVENTS, and a turn is assembled from several of them. An assistant
// paragraph is a `block{kind:text}`; a tool call is a `tool_intent` whose
// result arrives later as a separate `tool_result` naming the intent's seq.
// So tool rows are completed retroactively rather than parsed in place.
//
// Unknown event types fold as nothing and never throw -- the server's own
// contract is that the vocabulary grows, and one new variant must not take the
// transcript down with it.
std::vector<Message> parse_page_frames(const std::string& msg_json);
void install_paged_transcript(const std::string& page_json, Session& out);
void parse_queue(const std::string& hello_json, Session& out);
std::vector<SkillCatalogEntry> parse_skill_catalog(const std::string& msg_json);
std::string queue_op_command_json(QueueOpKind op, std::uint64_t input,
                                  const std::string& text = "");
std::string artifact_size_label(std::uint64_t bytes);
std::string artifact_row_text(const ArtifactRef& ref);

inline constexpr std::size_t kWireTagMaxBytes = 80;
inline constexpr const char* kUntypedWireTag = "(untyped)";
std::string sanitized_wire_tag(const std::string& raw);
std::string delivery_label_for(const std::string& source_kind, const std::string& task_id);
std::string undispatched_declared_calls_note(int declared, int dispatched);

// The `tokens` bag on an attach greeting -> ContextUsage.
//
// Exposed for the test for the same reason parse_sessions_reply is: it is the
// half worth pinning down and it needs no proxy, no credential and no socket.
// The choice it encodes — budget as the denominator, window ignored — is the
// whole point of the meter, and only a fixture can hold it still.
ContextUsage parse_context_usage(const std::string& hello_json);

// The brake keys on an attach greeting -> the Session.
//
// Exposed for the same reason parse_context_usage is: absence-means-false is
// the whole of the contract and the only thing that can hold it still is a
// fixture, not a socket.
void parse_session_brakes(const std::string& hello_json, Session& out);
void parse_plan_goal_state(const std::string& hello_json, Session& out);
void parse_pending_asks(const std::string& hello_json, Session& out);
struct ElementSeedOutcome {
    std::size_t folded = 0;
    std::size_t skipped = 0;
};
ElementSeedOutcome parse_element_state(const std::string& hello_json, Session& out);
bool element_facts_from_json(const std::string& element_json, ElementFacts* out);
// hello.state.{options,option_defaults,model_fallback} -> Session::model.
void parse_serving_model(const std::string& hello_json, Session& out);
// hello.state.pending_compaction -> Session::pending_compaction (absent/null
// = none owed).
void parse_pending_compaction(const std::string& hello_json, Session& out);
// The `compact` command's session-sub payload, exactly as the server's own
// ClientCmd spells it: `apply` and `instructions` only when set,
// `idempotency_key` always (one per gesture).
std::string compact_command_json(const CompactionRequest& request);
// The `input` command. The idempotency key rides only when the hello
// advertised input_idempotency: a server that does not honor it would leave
// the outbox believing a retry was safe when it was not.
std::string input_command_json(const std::string& text, const std::string& apply,
                               const std::string& local_id,
                               bool idempotency_advertised);


//
// Live text arrives BOTH ways, which is the trap. `block_delta{delta:"append"}`
// is a true increment and must be emitted as-is. A `value` frame (what
// attaching mid-turn hands you) and the settled `durable block` at the end
// both carry the WHOLE block, so emitting those verbatim after streaming the
// appends would print the reply twice. Kind says which, and the caller diffs
// only the accumulated ones.
struct LiveFrame {
    enum class Kind {
        Ignore,
        BlockStart,   // a new block began; the per-block buffer resets
        TextAppend,   // a TRUE append -- emit payload as-is
        Text,         // the ACCUMULATED text at this key -- diff before emitting
        Thinking,
        ToolCall,
        Title,
        Finished,
        // An increment of a block that is NOT the reply: the model's reasoning,
        // or the JSON argument object of a tool call. Both stream as
        // block_delta appends exactly like reply text does, and telling them
        // apart needs the block's kind, which only the `start` delta carries.
        ThinkingAppend,
        ToolInputAppend,
        AskRaised,
        AskSettled,
        // The serving model moved: a refusal handoff (payload = the model
        // now answering) or the session's pin changed (payload = the pin,
        // empty when unset).
        ModelFallback,
        ModelPinned,
        // A summarization round in flight (payload = the Progress as JSON,
        // see compaction.h) and the durable marker that ends it (payload =
        // JSON {"id": the frame's seq as the row id, "summary": text}).
        Compacting,
        Compacted,
        CompactRequested,
        CompactApplied,
        // The lane was retracted without a marker: the round was cancelled
        // or failed, and the running divider comes down with nothing to show.
        CompactionRetracted,
    };
    Kind kind = Kind::Ignore;
    // TextAppend/ThinkingAppend: the new text only. Text/Thinking: the whole
    // block so far. BlockStart: the block's kind. ToolCall/Title: a label.
    std::string payload;
};

// What kind of block is open at each block index of the current model call.
//
// THE FRAME THAT CARRIES THE ANSWER IS NOT THE FRAME THAT NEEDS IT. A live
// block arrives as `block_delta{delta:"start", index, kind:{kind:...}}`
// followed by `block_delta{delta:"append", index, text}` frames that name
// their index and NOTHING about what they are — reply text, reasoning and the
// JSON argument object of a tool call are byte-identical in shape. A
// stateless classifier can only guess, and guessing "text" concatenates all
// three into the reply.
//
// Indices are per model call and restart at 0, so `model_call_started` clears
// the map; a settled `block` also records its kind, which is what an append
// that arrives after attaching mid-block has to fall back on.
class LiveBlocks {
   public:
    void note(int index, std::string kind);
    void clear();
    // "" when this build has not been told -- the caller decides what an
    // unattributed increment is, and the only safe answer is the reply.
    [[nodiscard]] std::string kind_at(int index) const;

   private:
    std::unordered_map<int, std::string> kind_;
};

// One live turn, assembled from the frames of one `input`.
//
// Split out of run_turn so the assembly can be driven by a captured turn
// rather than only by a socket: the defect this exists to prevent (the reply
// bubble filling with reasoning and tool-call JSON) is invisible to every
// offline test if the only way to reach the fold is over the network.
class LiveTurn {
   public:
    // Feed one decoded server message. Returns false once the run has
    // finished, at which point `assembled()` is the reply and the caller
    // should stop reading.
    bool feed(const nlohmann::json& msg, const StreamSink& sink);
    [[nodiscard]] const Message& assembled() const { return final_; }
    [[nodiscard]] Message& assembled() { return final_; }

    void seed_asks(const nlohmann::json& state, const StreamSink& sink);

    using ChildCauseMap =
        std::map<std::pair<std::string, std::uint64_t>, std::uint64_t>;
    void share_child_causes(ChildCauseMap* causes) { causesShared_ = causes; }
    void set_boundary(int64_t boundary) { boundary_ = boundary; }

   private:
    bool drop_settled_ask(const std::string& frame_json);
    bool fold_child_update(const std::string& frame_json);
    void upsert_ask(nlohmann::json entry);
    void emit_asks(const StreamSink& sink) const;

    LiveBlocks blocks_;
    int64_t boundary_ = 0;
    Message final_;
    // What the sink has already been told about the OPEN text block.
    std::string emitted_;
    std::vector<nlohmann::json> asks_;
    nlohmann::json children_ = nlohmann::json::array();
    ChildCauseMap childCause_;
    ChildCauseMap* causesShared_ = nullptr;
    bool asksKnown_ = false;
};

// Classify one `{"type":"frame",...}` server message. Never throws; anything
// unrecognised is Ignore, because the event vocabulary grows.
//
// TWO ENTRY POINTS, and the _parsed one is what production uses. The websocket
// receive loop has already parsed each frame to read its "type", so handing
// this the string form meant dump()-ing that object back to text and parsing
// it again — parse -> dump -> parse for every frame, at token rate, measured
// at 2.3 us/frame against 0.02 us for reading the parsed object.
//
// DELIBERATELY NOT AN OVERLOAD. nlohmann::json converts implicitly from a
// string literal, so `classify_live_frame("")` against a json overload is
// ambiguous rather than obvious -- it broke four existing call sites the
// moment it was tried. Two names, no trap.
LiveFrame classify_live_frame_parsed(const nlohmann::json& root);
LiveFrame classify_live_frame(const std::string& msg_json);

// The same classifier, told what it is looking at. `blocks` is updated as
// starts and settled blocks go past, so an append can be attributed to the
// block it belongs to. This is the overload production uses; the stateless
// one above cannot tell reasoning from a reply and says so by calling every
// unattributed increment text.
LiveFrame classify_live_frame_parsed(const nlohmann::json& root,
                                     LiveBlocks& blocks);

// Fold a durable `session_renamed` frame onto a summary's title.
//
// The rename echo is the ONLY thing that may change a title: the client asks,
// the server settles, and this is where the settled value lands. Returns false
// (leaving `summary` untouched) for any other frame, a titleless rename, or
// text that is not a frame at all — the same never-throw contract the rest of
// the fold has.
bool fold_session_renamed(const std::string& msg_json, SessionSummary& summary);
// spec 115: the patch's wire shape, and the merged-options echo.
nlohmann::json session_options_patch_json(const SessionOptionsPatch& patch);
bool fold_options_changed(const std::string& msg_json, SessionOptionsEcho& out);
bool echo_satisfies_patch(const SessionOptionsPatch& patch, const SessionOptionsEcho& echo);
enum class PatchSettle { Ignore, Settled, Refused };
// Boundary gate (hello.boundary; only durable seq > boundary) + postcondition
// (the echo reflects every touched knob) + typed error = refusal.
PatchSettle settle_options_patch(const std::string& msg_json, int64_t boundary,
                                 const SessionOptionsPatch& patch,
                                 SessionOptionsEcho& echo, std::string& refusal);
// The production wait loop over any message source (the socket's queue in
// production, a scripted sequence in tests): a discarded json from `next`
// means the source ran dry -> failure(dry_note()), an UNKNOWN outcome.
Result<SessionOptionsEcho> await_options_patch(
    const std::function<nlohmann::json(std::chrono::steady_clock::time_point)>& next,
    std::chrono::steady_clock::time_point deadline, int64_t boundary,
    const SessionOptionsPatch& patch, const std::function<std::string()>& dry_note);

// Accumulated live text -> the increment StreamSink wants. Exposed for the
// test: getting this wrong duplicates or drops text in a live bubble, and it
// is invisible until you watch a real reply arrive.
std::string delta_from_accumulated(const std::string& emitted,
                                   const std::string& accumulated);

}  // namespace journal

}  // namespace api
