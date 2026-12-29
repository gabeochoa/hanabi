#pragma once

// Domain model for the Hanabi client.
//
// These types are intentionally backend-agnostic. Nothing here names or
// encodes any particular service's wire format — an adapter (see client.h)
// is responsible for mapping whatever the configured backend returns into
// these plain structs. The rest of the app only ever sees these.

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../core/session_origin.h"

namespace api {

// Role of a single message in a conversation transcript.
enum class Role : std::uint8_t {
    User,
    Assistant,
    System,
    Tool,
};

// WHAT a transcript row is, as distinct from WHO authored it (Role).
//
// A session emits far more than four authors' worth of things. The wire's own
// vocabulary is ~90 event types (the journal backend's `SessionEvent`), and the ones a
// reader needs are not all speech: a skill being loaded, a node being
// attached, a child session being spawned and settling, a delivery the
// platform made into this session. With Role as the only axis, every one of
// them had to be somebody TALKING or be dropped, and they were dropped —
// "you are missing thinking and deliveries", "you are missing subagents",
// "you are missing nodes", "you are missing skills", all one root cause.
//
// Role stays what it is: the author, for the rows that have one. This says
// what the row IS, and the renderer keys its treatment off it. They are
// deliberately two fields — a Delivery is authored by the platform and a
// SubAgent row by the agent, and collapsing that into one enum would force
// every switch over Role (author label, bubble colour, tool piling, the find
// index) to grow cases for things that are not authors.
//
// APPEND-ONLY, same reason as ThreadState: these are persisted to the on-disk
// transcript cache as their integer values.
enum class EventKind : std::uint8_t {
    // Somebody said something: the row's text is the message. Role says who.
    Text,
    // The model's reasoning. Not the answer, and never presented as one.
    Thinking,
    // A tool call (Role::Tool). Its result folds back into the same row.
    ToolCall,
    // A child session this thread spawned, and how it ended.
    SubAgent,
    // A worker node attached, detached, granted or released.
    Node,
    // A skill loaded into the session.
    Skill,
    // Something the PLATFORM put into this session rather than the human: a
    // child's settlement, a peer session's message, a subscription firing.
    // Its own kind because a delivery reads as the user talking otherwise,
    // and it is not the user — nobody typed it.
    Delivery,
    // A server notice, and the agent's own status testimony.
    Notice,
    Status,
    // A durable event whose `type` this build does not know. Drawn as a muted
    // one-liner naming the wire tag rather than dropped, because a reader who
    // can see "this build cannot draw a X" can say so, and a reader looking
    // at a gap cannot.
    Unsupported,
    Plan,
    Goal,
    // A compaction marker: earlier messages were summarized and the stored
    // summary (the row's text) stands in for them. Drawn as a divider with the
    // summary behind a disclosure, never as a message, because nobody said it.
    Compaction,
    Artifact = 13,
    Element = 14,
    RunOutcome = 15,
    // A question or approval, kept where it arrived. The dock owns
    // answering while it's pending; this row is the record, and it
    // outlives the resolution.
    Ask = 16,
    // Where a forked journal begins. The tag is the whole model: this
    // repo's contract names `fork_boundary` and places it at a forked
    // journal's genesis, but it documents no payload field, so the row
    // carries no text, label or source identity to invent one from.
    ForkBoundary = 17,
};

struct AskFacts {
    std::string kind;    // "approval", or a form
    std::string tool;
    std::string action;  // accept / decline / cancel, empty while pending
    std::string by;      // who settled it, as the wire named them
    std::string answer;
    std::string child_session;
    std::int64_t settled_at = 0;
    bool operator==(const AskFacts&) const = default;
};

struct ElementFacts {
    std::string instance;
    std::uint64_t revision = 0;
    std::string placement;
    std::string element;
    std::string projection;
    std::string title;
    std::uint64_t run = 0;
    std::string artifact_id;
    std::string artifact_version_id;
    std::uint64_t anchor_seq = 0;
    // A std/Table's cells as text (api/element_table.h), one row a line;
    // empty when the emit carried none and the projection is all there is.
    std::string table_text;
    // Native-kind tone (std/StatusDot: neutral/info/success/warning/danger);
    // empty for other kinds. See api/element_kinds.h ('the reference').
    std::string native_tone;
    // A std/Chart's plot as fence-chart JSON (api/element_chart.h), from
    // inline series, rows+encoding, or segments; empty when the emit
    // carried no drawable chart and the text lines are all there is.
    std::string chart_source;
    // The annotated tree the server journaled with the card, as its JSON
    // bytes (api/element_tree.h), capped at parse time. Empty for a card
    // journaled before annotations, one past the cap, and every fixture
    // built by hand -- those keep the projection reading above. Kept as
    // bytes rather than structs so the disk cache, equality and the plan
    // cache's hash all read the same thing the wire sent.
    std::string tree_json;
    // A saved artifact's viewer address, when the emit carried one. The
    // web door points there instead of at the session.
    std::string artifact_url;

    [[nodiscard]] bool present() const { return !instance.empty(); }
    bool operator==(const ElementFacts&) const = default;
};

enum class ArtifactFetch { Idle, Pending, Ready, Unavailable };

struct ArtifactRef {
    std::string id;
    std::string version;
    std::string file;
    std::string media_type;
    std::uint64_t size_bytes = 0;
    int file_count = 0;
    std::int64_t shown_seq = 0;
    bool hidden = false;
    std::string local_path;
    // The read stopped at the cap and local_path holds a prefix, not the
    // file. The preview says so, and Download still gets the whole thing.
    bool truncated = false;
    ArtifactFetch fetch = ArtifactFetch::Idle;
    std::string unavailable_reason;

    [[nodiscard]] bool empty() const { return id.empty(); }
    [[nodiscard]] bool has_metadata() const { return !media_type.empty(); }
    [[nodiscard]] bool is_image() const {
        return media_type == "image/png" || media_type == "image/jpeg" ||
               media_type == "image/gif" || media_type == "image/webp" ||
               media_type == "image/bmp";
    }
    [[nodiscard]] bool is_audio() const {
        return media_type.rfind("audio/", 0) == 0;
    }
    bool operator==(const ArtifactRef&) const = default;
};

struct ArtifactContent {
    std::string bytes;
    std::string media_type;
    std::string file_name;
    int http_status = 0;
    // The read stopped at the preview cap: `bytes` is a prefix, and
    // `total_bytes` is what the server said the whole file weighs (0 when
    // it didn't say). Refusing the read outright left a large report with
    // no preview and no exit; a prefix with a banner is the reference's
    // answer, and Download streams the rest.
    bool truncated = false;
    std::uint64_t total_bytes = 0;
};

// High-signal attention state of a thread. This is the single notion the UI
// uses to decide whether a row shouts (dot + bold) or stays calm. It is
// deliberately backend-agnostic: an adapter maps whatever a real service
// reports into one of these. The mock supplies a spread of states so the UI
// has something real to render; the http adapter simply leaves it Unknown.
//
//   Attention  — DONE or WAITING-ON-YOU. The only state that earns a dot+bold.
//   Ready      — agent-verified, ready for the user to review (no test step).
//   Running    — a run is LIVE right now (isProcessing / resolved kind
//                "running"). Dimmed and quiet, never nudges.
//   Working    — the agent's own last testimony said it was working, but NO
//                run is live. Distinct from Running because the two are
//                different facts and the list says so: a thread whose run has
//                ended must not wear a spinner. The wire carries both halves
//                separately — a `status.state` of "working" and a `running`
//                flag — and collapsing them was hanabi telling the reader a
//                run was live when it was not.
//   Parked     — muted. Greyed, never counts, never nudges.
//   Archived   — retired. Greyed, low-signal.
//   Unknown    — no state info (default for the generic http adapter). On a
//                thread that has a tag, this means the TAG is the whole of
//                what is known: nothing testified, only an outcome landed.
//
// APPEND-ONLY. These are persisted to the on-disk session cache as their
// integer values (disk_cache.cpp `{"state", static_cast<int>(...)}`), so
// inserting a member in the middle silently reinterprets every cached row —
// yesterday's Running reads back as today's Working. New members go at the
// end, whatever the reading order would prefer.
enum class ThreadState : std::uint8_t {
    Unknown,
    Attention,
    Ready,
    Running,
    Parked,
    Archived,
    Working,
};

// At most one tag chip is shown per row, and only when relevant.
//
// Failed is the fifth member of the vocabulary the backend actually speaks
// (`status.state` is one of working / waiting / blocked / done / failed —
// The reference app models the same five in `Wire/Vocabulary.swift:StatusState`).
// hanabi carried four of them and folded failure into Blocked, which made a
// run that DIED read as a run that is waiting for you: the same row, the same
// glyph, the opposite ask. A failed thread still rides in the Blocked smart
// view (see ecs::model::in_blocked_view) — the reference app puts it there too — it just
// stops claiming to be a decision you owe someone.
//
// Waiting is the sixth, and it is the half of `waiting` that is not Review.
// The backend's five status words are working / waiting / blocked / done /
// failed, and hanabi folded `waiting` into Blocked unless it also carried an
// explicit review flag — so a thread waiting for an ANSWER and a thread whose
// run is blocked wore the same mark. The reference app 0.6.5 split them (IconTable's
// `blocked` and `review` share a shape and differ in colour), and this is the
// same split one layer down: both still want the reader, and the mark says
// which kind of wanting it is.
//
// APPEND-ONLY, for the same reason ThreadState is.
enum class ThreadTag : std::uint8_t {
    None,
    Blocked,
    Review,
    Done,
    Failed,
    Waiting,
};

// Local-first sync state for anything with a "on this device" vs "confirmed on
// the server" distinction (a sent message, a queued/outbox item). Drives a
// small trailing glyph (messaging-style checks) so the user always knows whether
// their work is merely LOCAL or actually PERSISTED to the backend.
//   None        — not applicable (e.g. a message that came FROM the server on
//                 load — it's inherently synced; we don't badge those).
//   LocalOnly   — saved on this device only (in the local outbox), not yet sent.
//   Persisting  — send in flight to the server.
//   Synced      — confirmed accepted by the server.
//   Failed      — send failed; held locally, will retry.
enum class SyncState : std::uint8_t {
    None,
    LocalOnly,
    Persisting,
    Synced,
    Failed,
};

// One file attached to an authored message. `path` is this client's durable
// local copy when it has one; `file_id` is the backend's durable handle when it
// has one. Either can be empty, but a staged attachment always has a path and a
// transcript attachment always has a name and media type.
struct Attachment {
    std::string path;
    std::string name;
    std::string media_type;
    std::string file_id;
    std::uint64_t size_bytes = 0;
    // A capture's app-text file carries its own contents here, so the
    // composer can show what will go without reading the file every frame.
    // Empty for every ordinary attachment; the file at `path` is still the
    // thing that sends, and this is only its preview.
    std::string capture_text{};
    // A folder dropped on a thread that runs on this Mac stages as
    // its PATH, never as an upload: `path` is the folder where it
    // sits, `folder_node` is the attached node that proved the
    // thread can reach this disk, and the send turns the chip into
    // a line of message text instead of a file. It rides this list
    // so the strip, the draft store and removal keep one rule.
    bool folder_path = false;
    std::string folder_node{};

    [[nodiscard]] bool is_image() const {
        return media_type.rfind("image/", 0) == 0;
    }
    bool operator==(const Attachment&) const = default;
};

struct OutgoingTarget {
    int pane_index = -1;
    std::string session_id;
    std::string draft_key;

    [[nodiscard]] bool valid() const {
        return pane_index >= 0 && !draft_key.empty();
    }
    bool operator==(const OutgoingTarget&) const = default;
};

// The launch tuning a NEW session is created with (the journal backend `create`'s
// `options.llm`): the person's stored defaults for new conversations, read
// ONCE at the moment the kickoff is requested and carried on the request --
// the worker never reads mutable Settings. "" = no pin for that knob; a
// create with neither carries no `options` at all. Only a create reads it: a
// message to an existing session leaves the session's own tuning alone.
struct LaunchTuning {
    std::string model;
    std::string effort;
    // Reserve the Sensitive transition at birth (`options.control.may_add`,
    // the reference's 0.8.3): the agent may ASK to switch this thread to the
    // sensitive company policy; a person still approves, and an approved
    // switch is permanent. Set only when the viewer's rollout gate admitted.
    bool allowSensitiveSwitch = false;
    // Born Sensitive (`options.control.initial_modes`, the reference's
    // bornSensitiveControl): the first message already runs under the
    // sensitive company policy. Permanent once selected. Wins over the
    // reserve above -- a thread born Sensitive has nothing left to add.
    bool bornSensitive = false;
    // The compaction boundary to ask for (`options.llm.autocompact_pct`):
    // the one the person set on the web (synced `autocompactPct`), so a new
    // thread compacts where theirs do on the web (the reference's iss-xxxx).
    // 0 = omitted: the harness's own rule applies.
    int autocompactPct = 0;
    // The harness a compose surface chose ("" = the server's default), and
    // the llm choices that only mean anything at birth. The dropdown lists
    // only kinds the models reply offers this caller.
    std::string harness = "";
    std::string selection = "";
    bool fast = false;
    [[nodiscard]] bool empty() const {
        return model.empty() && effort.empty() && !allowSensitiveSwitch && !bornSensitive &&
               autocompactPct == 0 && harness.empty() && selection.empty() && !fast;
    }
    bool operator==(const LaunchTuning&) const = default;
};

// The server's three boundaries for an input. "Steer" is the first one:
// the run reads the message after its current tool round and keeps going.
// Interrupt is a different act, and naming both with one boolean is how
// Hanabi ended up stopping work every time somebody meant to steer it.
enum class Apply { AfterToolRound, EndOfTurn, Interrupt };

inline const char* apply_wire(Apply a) {
    switch (a) {
        case Apply::AfterToolRound: return "after_tool_round";
        case Apply::EndOfTurn: return "end_of_turn";
        case Apply::Interrupt: return "interrupt";
    }
    return "after_tool_round";
}
inline Apply apply_from_wire(std::string_view v) {
    if (v == "end_of_turn") return Apply::EndOfTurn;
    if (v == "interrupt") return Apply::Interrupt;
    return Apply::AfterToolRound;
}

struct OutgoingMessage {
    std::string local_id;
    std::string text;
    std::vector<Attachment> attachments;
    LaunchTuning launch;  // meaningful for a kickoff (create) only
    // The worker node a NEW thread should be born with. Read only by the
    // create path; a reply to an existing thread ignores it.
    std::string node_id;
    // The name the person typed in the New Thread page's optional "Thread
    // name" field (Issues iss-xxxx; the reference's pendingThreadName). Empty
    // keeps the old naming (the first line of the prompt). Read only by the
    // create path.
    std::string title;
    // The Space a compose surface chose. Creation itself is personal; the
    // loader files the returned session through the same refile write the
    // row menu uses, so a filing refusal can't lose the conversation.
    std::string space_id;
    std::string folder_id;
    // Every node the compose surface staged. The create frame carries the
    // first; the loader attaches the rest to the returned session.
    std::vector<std::string> node_ids;
    // Whether an unnamed create leaves the naming to the server (Issues
    // iss-xxxx; the reference's ThreadTitle.createTitle with automatic naming
    // on). Stamped from Settings at the kickoff boundary
    // (AppComponent::request_kickoff), like the launch defaults; the create
    // path reads it and sends no title when it is set and no name was typed.
    // Defaults to the reference's default (on) so a message built away from
    // that boundary behaves as a fresh install does.
    bool auto_name_threads = true;
    bool auto_retry = true;
    // When the server should take this up. The standing choice is stamped
    // at the composer, so a retry or a held upload cannot quietly change
    // its boundary because a setting moved while it waited.
    Apply apply = Apply::AfterToolRound;
    [[nodiscard]] bool interrupt() const { return apply == Apply::Interrupt; }
    bool attachment_delivery_started = false;
    // The folder-path chips this send consumed, by path. Their paths
    // are already lines of `text`; this only tells the composer
    // which chips to retire, so it never reaches a transport or the
    // outbox (a restored draft keeps the words, chip and all).
    std::vector<std::string> folder_paths;
    OutgoingTarget target;
};

// One message inside a session transcript.
struct Message {
    Message() = default;
    // The five fields every transcript row has, in the order the fixtures
    // have always written them: {id, role, text, created_at, subtitle}. The
    // rest of the struct is tool-call, attachment and sync metadata that is
    // set by name where it applies. Spelled as a constructor so a row that
    // states five fields is a row that MEANS five fields, not an aggregate
    // that happens to leave twelve unsaid (-Wmissing-field-initializers fired
    // 441 times on the mock's fixtures for exactly that).
    Message(std::string id_, Role role_, std::string text_,
            int64_t created_at_ = 0, std::string subtitle_ = {})
        : id(std::move(id_)),
          role(role_),
          text(std::move(text_)),
          created_at(created_at_),
          subtitle(std::move(subtitle_)) {}

    std::string id;
    Role role = Role::Assistant;
    // Small facts together, as in SessionSummary; comments stay below.
    EventKind kind = EventKind::Text;
    SyncState sync = SyncState::None;
    bool thinking_streaming = false;
    bool tool_background = false;
    std::string text;
    // Unix epoch seconds. 0 means "unknown".
    int64_t created_at = 0;
    // Optional short tag for tool/system messages (e.g. a tool name). For a
    // Role::Tool message this carries the TOOL NAME (e.g. "bash", "ipython") —
    // the transcript's tool-row renderer keys its label + wrench icon off it.
    std::string subtitle;

    // --- Real tool-call metadata (Role::Tool messages) --------------------
    // The generic http adapter emits these for Role::Tool messages split out
    // of an assistant message's interleaved blocks (see http_client.cpp's
    // block-splitting parser). They carry REAL values from the backend so the
    // tool-row renderer can show the true output / status / duration instead
    // of hashing plausible-looking fakes from the id. Append-only fields: a
    // renderer that doesn't read them is unaffected; the mock leaves them
    // empty/zero (its Tool messages already read fine from subtitle+text).
    //   tool_result       — the tool's captured output (for the nested sub-row)
    //   tool_status        — "completed" / "failed" / "" (drives the check mark)
    //   tool_duration_ms   — completedAt - startedAt in ms; 0 = unknown
    //   tool_node          — the node/host the tool ran on (from tool input),
    //                        e.g. "cli:laptop"; empty = unknown (renderer shows
    //                        nothing rather than a fabricated node).
    std::string tool_result;
    std::string tool_status;
    int64_t tool_duration_ms = 0;
    std::string tool_node;
    int64_t thinking_duration_ms = 0;
    // The reasoning block is still open. Rows can land after it -- a call
    // the model made while the block was still arriving -- so "nothing
    // came after it" was never the fact, and inferring it from a running
    // call would animate settled reasoning in an ordinary run.
    int64_t tool_timeout_ms = 0;
    int64_t tool_check_ms = 0;
    // The server's own stamps for this call (ui/tool_clock.h). Zero means
    // the wire didn't carry that fact, never that it happened at the epoch.
    int64_t tool_intent_ms = 0;
    int64_t tool_dispatched_ms = 0;
    int64_t tool_detached_ms = 0;
    int64_t tool_settled_ms = 0;
    //   tool_input         — the call's raw JSON arguments, kept ONLY for an
    //                        edit or a write (api/session_changes.h folds them
    //                        into the files-changed panel); empty otherwise, so
    //                        a shell or a read pays nothing for it.
    std::string tool_input;

    // Optional inline image (agent surface): a LOCAL filesystem path to an
    // image the agent produced/attached (e.g. a screenshot). When set, the
    // transcript renders the decoded image inline under the message text at
    // column width. Empty = no image (the common case). Kept a local path
    // (not a URL) so rendering never blocks on the network; a future adapter
    // can download a remote image to the cache dir and set this.
    std::string image_path;

    // Local-first sync badge (see SyncState). Defaults to None: a message
    // parsed from the server on transcript load is inherently synced and shows
    // no badge. A locally-authored message (optimistic send / outbox) sets this
    // to LocalOnly → Persisting → Synced/Failed so the transcript shows a
    // messaging-style check reflecting whether the work has reached the server.

    // The RUN this message closed, as the backend's own word for how it ended
    // ("completed", "failed", "interrupted", ...) — empty on every message
    // that did not end a run, which is nearly all of them. The transcript
    // draws a rule with that word centred in it below the message.
    //
    // A run ending is an EVENT, not a message: the backend reports it as its
    // own row (the reference app's `runFinished`, which `TranscriptView`
    // renders through `runSeparator`). Modelling it as a fifth Role would have
    // forced every switch over Role — author label, bubble colour, tool
    // piling, the find index — to grow a case for something that is not an
    // author and has no text, so it rides on the message it follows instead.
    // The cost of that choice is that a run which produced NO message cannot
    // be drawn at all; nothing in the mock or either adapter emits one today,
    // and the alternative was worse.
    //
    // Free string rather than an enum for the same reason the reference app keeps it one:
    // the divider prints the word the server said, so an outcome this build
    // predates still reads instead of rendering as "unknown".
    std::string run_outcome;
    std::string run_note;

    // What this row IS (see EventKind). LAST, and defaulted, because the mock
    // builds Messages by aggregate initialization — a member inserted above
    // this line silently reinterprets every one of those literals.
    std::string local_id;
    // Who wrote a user row, when the journal names someone. Empty is the
    // ordinary case and means the reader; a name without an id still gets
    // initials, and an id without a name never becomes a letter.
    std::string author_id;
    std::string author_name;
    std::string notice_info;  // a notice's info bag, as written
    std::string wake_detail;  // the rest of a wake, for its tooltip
    std::vector<Attachment> attachments;
    // Cards this message carried, as the JSON array the provider sent
    // (api/chat_widgets.h reads it). Empty for nearly every message, and
    // for every backend that doesn't send cards at all.
    std::string widgets_json;

    const ArtifactRef& artifact() const { return extras_ ? extras_->artifact : empty_extras().artifact; }
    const ElementFacts& element() const { return extras_ ? extras_->element : empty_extras().element; }
    const AskFacts& ask() const { return extras_ ? extras_->ask : empty_extras().ask; }
    AskFacts& ask_mut() { return own_extras().ask; }
    ArtifactRef& artifact_mut() { return own_extras().artifact; }
    ElementFacts& element_mut() { return own_extras().element; }
    bool has_artifact() const { return extras_ && !extras_->artifact.id.empty(); }
    bool has_element() const { return extras_ && !extras_->element.element.empty(); }

private:
    struct Extras {
        ArtifactRef artifact;
        ElementFacts element;
        AskFacts ask;
    };
    static const Extras& empty_extras() {
        static const Extras e;
        return e;
    }
    Extras& own_extras() {
        if (!extras_) extras_ = std::make_shared<Extras>();
        else if (extras_.use_count() > 1) extras_ = std::make_shared<Extras>(*extras_);
        return *extras_;
    }
    std::shared_ptr<Extras> extras_;
};

inline bool carries_run_terminal(const Message& m) {
    if (m.kind == EventKind::Thinking || m.kind == EventKind::Unsupported ||
        m.kind == EventKind::RunOutcome ||
        m.kind == EventKind::ForkBoundary)
        return false;
    if (m.role == Role::Assistant && m.subtitle == "thinking") return false;
    if (m.role == Role::Tool) return true;
    switch (m.kind) {
        case EventKind::Text:
        case EventKind::Delivery: {
            for (const char c : m.text)
                if (c != '\n' && c != '\r') return true;
            return !m.attachments.empty();
        }
        default: return true;
    }
}

// One worker node the caller could give a thread, as the roster reports it.
struct NodeInfo {
    std::string id;
    std::string os;
    std::string host_class;
    int64_t last_seen_ms = 0;
};

// Text almost no catalog row carries, held only when a row has some.
//
// A std::string is 24 bytes whether it holds anything or not, and the
// live catalog made that visible: well over a hundred thousand rows in
// the client, most of them again in the app, with frozen, parked,
// forked and filing fields empty on nearly every one. Boxing the rare
// ones takes each from 24 bytes a row to a pointer, at the cost of an
// allocation for the rows that really carry the fact. Copies copy the
// text, because summaries are values everywhere else too.
class RareText {
   public:
    RareText() = default;
    RareText(std::string text) { *this = std::move(text); }
    RareText(const char* text) { *this = std::string(text ? text : ""); }
    RareText(const RareText& other)
        : text_(other.text_ ? std::make_unique<std::string>(*other.text_)
                             : nullptr) {}
    RareText(RareText&&) = default;
    RareText& operator=(const RareText& other) {
        if (this != &other) *this = other.str();
        return *this;
    }
    RareText& operator=(RareText&&) = default;
    RareText& operator=(std::string text) {
        text_ = text.empty() ? nullptr
                             : std::make_unique<std::string>(std::move(text));
        return *this;
    }
    RareText& operator=(const char* text) {
        return *this = std::string(text ? text : "");
    }
    [[nodiscard]] const std::string& str() const {
        static const std::string empty;
        return text_ ? *text_ : empty;
    }
    operator const std::string&() const { return str(); }
    operator std::string_view() const { return str(); }
    [[nodiscard]] bool empty() const { return !text_; }
    void clear() { text_.reset(); }
    [[nodiscard]] std::size_t rfind(const char* needle, std::size_t at) const {
        return str().rfind(needle, at);
    }
    [[nodiscard]] std::size_t size() const { return str().size(); }
    [[nodiscard]] std::size_t find(char c, std::size_t at = 0) const {
        return str().find(c, at);
    }
    [[nodiscard]] std::string substr(std::size_t at,
                                     std::size_t n = std::string::npos) const {
        return str().substr(at, n);
    }
    [[nodiscard]] std::size_t find_first_not_of(const char* chars) const {
        return str().find_first_not_of(chars);
    }
    friend bool operator==(const RareText& a, const std::string& b) { return a.str() == b; }
    friend bool operator==(const RareText& a, const char* b) { return a.str() == b; }
    friend bool operator==(const RareText& a, const RareText& b) { return a.str() == b.str(); }
    friend bool operator!=(const RareText& a, const std::string& b) { return !(a == b); }
    friend bool operator!=(const RareText& a, const char* b) { return !(a == b); }
    friend bool operator!=(const RareText& a, const RareText& b) { return !(a == b); }

   private:
    std::unique_ptr<std::string> text_;
};

// The nodes a row is attached to, and its policy modes: the same bargain
// as RareText. An empty vector is 24 bytes and an empty optional of one
// is 32, paid by every catalog row for facts a handful carry. Standard
// is the one empty set that must stay distinguishable from absence, so
// ControlModes keeps the presence bit beside the pointer rather than
// allocating an empty vector a row.
class RareNodes {
   public:
    RareNodes() = default;
    RareNodes(std::vector<std::string> nodes) { *this = std::move(nodes); }
    RareNodes(std::initializer_list<const char*> nodes) {
        *this = std::vector<std::string>(nodes.begin(), nodes.end());
    }
    RareNodes(const RareNodes& o)
        : nodes_(o.nodes_ ? std::make_unique<std::vector<std::string>>(*o.nodes_) : nullptr) {}
    RareNodes(RareNodes&&) = default;
    RareNodes& operator=(const RareNodes& o) {
        if (this != &o) *this = o.nodes();
        return *this;
    }
    RareNodes& operator=(RareNodes&&) = default;
    RareNodes& operator=(std::vector<std::string> nodes) {
        nodes_ = nodes.empty() ? nullptr
                               : std::make_unique<std::vector<std::string>>(std::move(nodes));
        return *this;
    }
    RareNodes& operator=(std::initializer_list<const char*> nodes) {
        return *this = std::vector<std::string>(nodes.begin(), nodes.end());
    }
    [[nodiscard]] const std::vector<std::string>& nodes() const {
        static const std::vector<std::string> empty;
        return nodes_ ? *nodes_ : empty;
    }
    [[nodiscard]] bool empty() const { return !nodes_; }
    [[nodiscard]] std::size_t size() const { return nodes().size(); }
    [[nodiscard]] std::size_t capacity() const { return nodes().capacity(); }
    void clear() { nodes_.reset(); }
    void push_back(std::string node) {
        if (!nodes_) nodes_ = std::make_unique<std::vector<std::string>>();
        nodes_->push_back(std::move(node));
    }
    [[nodiscard]] auto begin() const { return nodes().begin(); }
    [[nodiscard]] auto end() const { return nodes().end(); }
    [[nodiscard]] const std::string& operator[](std::size_t i) const { return nodes()[i]; }

   private:
    std::unique_ptr<std::vector<std::string>> nodes_;
};

class ControlModes {
   public:
    ControlModes() = default;
    ControlModes(std::vector<std::string> modes) { *this = std::move(modes); }
    ControlModes(const std::optional<std::vector<std::string>>& modes) { *this = modes; }
    ControlModes(const ControlModes& o) : present_(o.present_) {
        if (o.modes_) modes_ = std::make_unique<std::vector<std::string>>(*o.modes_);
    }
    ControlModes(ControlModes&&) = default;
    ControlModes& operator=(const ControlModes& o) {
        if (this != &o) *this = o.present_ ? std::optional<std::vector<std::string>>(o.modes())
                                            : std::nullopt;
        return *this;
    }
    ControlModes& operator=(ControlModes&&) = default;
    ControlModes& operator=(std::vector<std::string> modes) {
        present_ = true;
        modes_ = modes.empty() ? nullptr
                               : std::make_unique<std::vector<std::string>>(std::move(modes));
        return *this;
    }
    ControlModes& operator=(std::initializer_list<const char*> modes) {
        return *this = std::vector<std::string>(modes.begin(), modes.end());
    }
    ControlModes& operator=(const std::optional<std::vector<std::string>>& modes) {
        if (!modes) { reset(); return *this; }
        return *this = *modes;
    }
    ControlModes& operator=(std::nullopt_t) { reset(); return *this; }
    void reset() { present_ = false; modes_.reset(); }
    [[nodiscard]] bool has_value() const { return present_; }
    explicit operator bool() const { return present_; }
    [[nodiscard]] const std::vector<std::string>& modes() const {
        static const std::vector<std::string> empty;
        return modes_ ? *modes_ : empty;
    }
    [[nodiscard]] const std::vector<std::string>& operator*() const { return modes(); }
    [[nodiscard]] const std::vector<std::string>* operator->() const { return &modes(); }
    operator std::optional<std::vector<std::string>>() const {
        return present_ ? std::optional<std::vector<std::string>>(modes()) : std::nullopt;
    }
    friend bool operator==(const ControlModes& a, const ControlModes& b) {
        return a.present_ == b.present_ && (!a.present_ || a.modes() == b.modes());
    }
    friend bool operator==(const ControlModes& a,
                           const std::optional<std::vector<std::string>>& b) {
        return a.present_ == b.has_value() && (!a.present_ || a.modes() == *b);
    }
    friend bool operator!=(const ControlModes& a, const ControlModes& b) { return !(a == b); }
    friend bool operator!=(const ControlModes& a,
                           const std::optional<std::vector<std::string>>& b) { return !(a == b); }

   private:
    std::unique_ptr<std::vector<std::string>> modes_;
    bool present_ = false;
};

// Lightweight summary of a session for the list view.
struct SessionSummary {
    std::string id;
    std::string title;
    // Unix epoch seconds of the most recent activity. 0 means "unknown".
    int64_t updated_at = 0;
    int64_t last_seq = 0;
    // Unix epoch seconds the session was CREATED. 0 means "unknown", which is
    // the usual answer: the journal backend `list` row carries no creation time,
    // so this is learned per session (Client::session_created_at) and kept in
    // a client-side store. Read by the sidebar's Oldest-first order only.
    int64_t created_at = 0;
    // "active" | "idle" | "archived" | "" (unknown). Kept as a free string so
    // the adapter can pass through whatever the backend reports.
    std::string status;
    // Optional preview snippet of the latest message.
    RareText preview;

    // High-signal attention model (see ThreadState / ThreadTag above). The
    // mock backend populates these; the generic http adapter leaves them at
    // their defaults so it degrades to a plain, calm list.
    ThreadState state = ThreadState::Unknown;
    ThreadTag tag = ThreadTag::None;
    // The small facts sit together. Scattered between the strings they
    // cost their own padding a row -- 528 bytes became 488 -- and a catalog
    // is thousands of rows the sidebar walks every rebuild. Their comments
    // stay with the groups below that explain them.
    bool starred = false;
    bool muted = false;
    bool title_is_human = false;
    bool frozen = false;
    bool replies_paused = false;
    bool control_modes_unreadable = false;
    bool hidden = false;
    bool asking = false;
    std::optional<bool> archive_override;
    int sub_agent_count = 0;
    int sub_agent_running_count = 0;
    // Where this row stood in the catalog that delivered it. Only the
    // child catalog means anything by it: archived children live in a
    // mapped file and live ones in a vector, and a fold or the sub-agent
    // list has to put the two halves back in the order they arrived in
    // rather than showing every live child before every archived one.
    // A child a delta delivers first takes a negative number, because a
    // new child joins the head of the list.
    int catalog_order = 0;
    std::optional<int> working_descendants;
    std::optional<int> parked_descendants;
    // Optional user-defined folder this thread is filed under ("" = none).
    RareText folder;
    // User-pinned to the top / Starred view.
    // Machine-local archive overlay; unset means "whatever `state` says".
    // The per-viewer route that would carry archive to the server is not
    // reachable from this client, so the local answer is the only one there
    // is — and it has to be able to say NOT archived about a thread the
    // backend reports archived, or Unarchive could never mean anything.
    // Silenced on THIS machine: the thread still changes state and still shows
    // it in the list, it just never raises a notification. Deliberately not
    // synced — which machine you want quiet on is a property of the machine.

    // --- Sub-agents, as a COUNT the list row can draw --------------------
    // How many child sessions this thread spawned, and how many of those are
    // still working. Two integers rather than the children themselves,
    // because the sidebar only ever renders "1" or "1/3" and holding a vector
    // per row would put the whole child catalog behind every list refresh.
    //
    // The pair, not a single number, is what makes the row readable: the
    // denominator only appears when some but not all children are live (see
    // ecs::model::sub_agent_label), and the live/settled distinction is what
    // the colour encodes. A single "count" could not say either.
    //
    // BOTH backends fill these. The mock counts Session::sub_agents. The
    // journal adapter folds them out of the session list itself: every
    // child session is its own row in the `list` reply carrying a `parent`
    // session id (the durable parent link — the journal backend spec 024, projected
    // into the catalog by spec 036 DEC-9), so the adapter tallies children
    // onto their parent and drops the child rows. The generic http adapter
    // reports no parentage and leaves both at 0, which renders as no column.

    std::string parent_id;
    RareText forked_from;

    // Where the session was started (`origin_application`, stamped once at
    // create, never rewritten) and whether a PERSON set its title
    // (`title_is_human`, skip-if-false on list rows). Together they say
    // whether a session is automation-born -- see is_automation_born below.
    std::string origin_application;
    RareNodes attached_nodes;

    // "space:<person_id>" when the thread is filed in a Space this viewer
    // can see, from the session->Space index (spaces_wire.h); "" otherwise.
    // Set on the catalogue by AppComponent::replace_sessions, never by the
    // list row (the row does not carry it). The sidebar groups by it first.
    RareText space_group;
    // "folder:<id>" when the thread is filed in one of the viewer's web-app
    // folders (api/folders_wire.h); "" otherwise. Stamped by the app, like
    // space_group.
    RareText web_folder;

    // --- Brakes the SERVER holds ------------------------------------------
    //
    //   frozen  — `frozen: {by, reason}` on the LIST ROW and on the attach
    //             greeting both (WireSessionSummary and WireState each carry
    //             it), which is what lets the list mark it without opening
    //             anything. Serve-time derived over the containment chain, so
    //             `frozen_by` is the SESSION at the root of the freeze and is
    //             not this thread when an ancestor is the one frozen. It
    //             outranks every other mark: a frozen thread can be running,
    //             and nothing the reader does changes that. The object's
    //             PRESENCE is the brake and `by`/`reason` are display metadata
    //             only, so a malformed `{}` still freezes -- fail closed.
    //   paused  — `channel_replies_paused`. ATTACH ONLY: it is a `WireState`
    //             key and the list row does not carry it, so this is known
    //             for a thread that has been opened and for no other. Copied
    //             onto the catalog row on load
    //             (AppComponent::apply_attach_brakes) so the mark survives the
    //             pane it was learned in -- everything that decides what the
    //             UI does reads the catalog row, not the pane's own copy.
    RareText frozen_by;
    RareText frozen_reason;

    // `archived_at_unix_ms` on the list row, the server's own archive stamp
    // (0 = unarchived). Held apart from `archive_override` — that one is this
    // Mac's answer and must still be able to say NOT archived about a thread
    // the server has archived — and REPLACED, never merged, on every refresh:
    // a row that lost its stamp was unarchived somewhere else.

    // The company-policy modes this session runs under (`control_modes`),
    // from a catalog row or an attach greeting. The optional is the point:
    // an empty set is Standard, said authoritatively, while an absent field
    // says this row cannot know -- and a client that read absence as
    // Standard would cache a sensitive transcript the first time a poll
    // answered without the key. `control_modes_unreadable` is a field that
    // arrived in a shape this build cannot read; storage refuses it, because
    // guessing Standard there is the same mistake with better manners.
    ControlModes control_modes;
    // `hidden: true` on the catalog row: the session asked not to be listed.
    // Absence and false read the same, since only an explicit true hides.
    // The server's own tree facts (`tree` on a fleet row), when it sent a
    // readable set: how many descendants are working, how many of those
    // are parked (`tree.descendants.parked` -- one level down, where a
    // reader of the top level never finds it), and what the newest parked
    // one is waiting on. Absent is unknown, never zero.
    RareText parked_wait;
    // A question is really parked here: pending asks on the attach, or on
    // a row that carried them. It is its own fact rather than a seventh
    // ThreadTag, because testimony still says what the run thinks it's
    // doing -- a thread can be working and asking at once, and folding
    // that into one tag is how asking disappeared into Waiting.
    int64_t server_archived_at_ms = 0;
    std::optional<int64_t> last_event_unix_ms;
    std::optional<int64_t> last_run_complete_unix_ms;
    std::optional<int64_t> parked_since_unix_ms;
};


// Whether a row's own modes name the sensitive policy. The latch in
// disk_cache answers the wider question -- whether this Mac has EVER been
// told so -- because a later row may carry no set at all.
inline bool session_is_sensitive(const SessionSummary& s) {
    if (!s.control_modes) return false;
    for (const std::string& mode : *s.control_modes)
        if (mode == "sensitive") return true;
    return false;
}

// Whether this row's own answer refuses storage: any non-empty set --
// sensitive, create-only protected, or a mode this build does not know --
// and a set it could not read. Standard is the allow list, so the list of
// refusals never has to be kept current.
inline bool session_modes_refuse_storage(const SessionSummary& s) {
    return s.control_modes_unreadable ||
           (s.control_modes.has_value() && !s.control_modes->empty());
}

// The session this one was forked from, or "" when it wasn't a fork. A row
// naming itself is a server shape this build can't act on, so it reads the
// same as no provenance rather than offering a door back into the room
// you're already in. The source need not be in the catalog -- archived, a
// child, or older than the page that came back -- because opening a named
// session was already allowed to outrun the list, and the pane says why
// when it can't show one.
inline const std::string& fork_source_of(const SessionSummary& s) {
    static const std::string none;
    return s.forked_from.str() == s.id ? none : s.forked_from.str();
}

// A sub-agent (child worker) running under a session. The transcript's
// sub-agent panel renders these in full; the sidebar renders only their COUNT
// (see SessionSummary::sub_agent_count), never the sub-agents themselves.
enum class SubAgentState {
    Running,
    Done,
    Blocked,
    Failed,
};

struct SubAgent {
    std::string id;
    std::string title;
    SubAgentState state = SubAgentState::Running;
    std::string note;
};

// Token accounting for one session, as the BACKEND reports it. Every field is
// the provider's own number; nothing here is estimated or derived.
//
// `budget_tokens` is the denominator, and it is deliberately the compaction
// budget rather than the model's context window. Hitting the budget is what
// summarises the thread out from under the reader; the window is trivia.
//
// `stale` means the reading predates content the server has not accounted for
// yet. It is rendered, not hidden — a stale number presented as live is a lie
// with a decimal point on it.
//
// Defaults mean "the backend said nothing", which is how an adapter that
// reports no accounting degrades to a plain figure with no bar.
struct ContextUsage {
    int64_t used_tokens = -1;
    int64_t budget_tokens = -1;
    bool stale = false;

    // The wider accounting the server serves on the attach
    // (hello.state.tokens, the journal backend WireTokens, spec 081): lifetime
    // durable totals and their cache split, the latest settled call, the
    // latest compaction's telemetry, and the sub-agent rollup. -1 = the
    // server did not say; nothing here is estimated.
    int64_t input_durable = -1;
    int64_t output_durable = -1;
    int64_t cache_read_durable = -1;
    int64_t cache_creation_durable = -1;
    int64_t last_call_input = -1;
    int64_t last_call_output = -1;
    int64_t last_call_cache_read = -1;
    int64_t last_call_cache_creation = -1;
    int64_t last_compaction_before = -1;
    int64_t last_compaction_after = -1;
    int64_t children_input = -1;
    int64_t children_output = -1;

    [[nodiscard]] bool counted() const { return used_tokens >= 0; }
    [[nodiscard]] bool has_denominator() const { return budget_tokens > 0; }
    [[nodiscard]] bool has_lifetime() const {
        return input_durable >= 0 || output_durable >= 0;
    }
};

struct SessionPlanStep {
    enum class Status {
        Pending,
        InProgress,
        Completed,
        Cancelled,
        Unknown,
    };

    std::string id;
    std::string text;
    std::string note;
    Status status = Status::Unknown;
};

struct SessionPlan {
    std::string title;
    std::vector<SessionPlanStep> steps;
    int64_t revision = 0;

    [[nodiscard]] int completed() const {
        int total = 0;
        for (const auto& step : steps)
            if (step.status == SessionPlanStep::Status::Completed) ++total;
        return total;
    }

    [[nodiscard]] const SessionPlanStep* current() const {
        for (const auto& step : steps)
            if (step.status == SessionPlanStep::Status::InProgress) return &step;
        return nullptr;
    }

    [[nodiscard]] bool finished() const {
        if (steps.empty()) return false;
        for (const auto& step : steps)
            if (step.status != SessionPlanStep::Status::Completed &&
                step.status != SessionPlanStep::Status::Cancelled)
                return false;
        return true;
    }

    [[nodiscard]] bool has_cancelled() const {
        for (const auto& step : steps)
            if (step.status == SessionPlanStep::Status::Cancelled) return true;
        return false;
    }

    // The composer chip's words, the reference's PlanChipText.label: "2 of
    // 5" beside a checklist glyph that says what is counted, so the noun is
    // not repeated. A finished plan keeps its outcome word (the reference's
    // glyph changes to a checked list; hanabi has the one glyph and says it).
    [[nodiscard]] std::string chip_label() const {
        if (finished()) return has_cancelled() ? "Plan cancelled" : "Plan complete";
        return std::to_string(completed()) + " of " + std::to_string(steps.size());
    }
};

enum class GoalPhase {
    Active,
    Paused,
    Blocked,
    Completed,
    Cleared,
    Unknown,
};

struct SessionGoal {
    std::string objective;
    std::string done_when;
    GoalPhase phase = GoalPhase::Unknown;
    std::string note;
    std::string set_by;
    int64_t revision = 0;
};

enum class AskKind {
    Form,
    Approval,
};

enum class AskControl {
    Text,
    Single,
    Multi,
    File,
};

enum class AskValueType {
    String,
    Number,
    Integer,
    Boolean,
};

enum class AskAction {
    Accept,
    Decline,
    Cancel,
};

struct AskOption {
    std::string value;
    std::string label;
    std::string detail;
};

struct AskQuestion {
    std::string key;
    std::string prompt;
    AskControl control = AskControl::Text;
    AskValueType value_type = AskValueType::String;
    std::vector<AskOption> options;
    std::string free_text_key;
    std::string free_text_label;
};

struct PendingAsk {
    uint64_t seq = 0;
    std::string owner_session;
    std::string child_session;
    std::string tool;
    std::string message;
    AskKind kind = AskKind::Form;
    std::string input;
    int64_t timeout_ms = 0;
    std::vector<AskQuestion> questions;
    bool schema_unreadable = false;
    bool child_keys_unknown = false;
    std::int64_t deadline_unix_ms = 0;
    // The server's bounds on a file answer (spec 476 FR7, the entry's
    // `file_limits`): the most base64 bytes one inline answer may carry
    // (0 = the entry carried none, so a file cannot be answered here), and
    // the media types the resolve path accepts (empty = any).
    std::int64_t file_max_b64 = 0;
    std::vector<std::string> file_media_types;

    [[nodiscard]] std::string id() const {
        std::string out;
        if (owner_session.size() + child_session.size() > 16)
            out.reserve(owner_session.size() + child_session.size() + 22);
        out += owner_session;
        out += '/';
        out += child_session;
        out += '#';
        out += std::to_string(seq);
        return out;
    }

    [[nodiscard]] std::string answering_session() const {
        return child_session.empty() ? owner_session : child_session;
    }

    [[nodiscard]] bool has_file_question() const {
        for (const auto& q : questions)
            if (q.control == AskControl::File) return true;
        return false;
    }

    // Whether a file question can be answered from here: the entry named
    // its bounds, and the ask is this session's own (a child's file keys
    // reach the parent without them).
    [[nodiscard]] bool file_answerable() const {
        return file_max_b64 > 0 && child_session.empty();
    }

    [[nodiscard]] int answerable_questions() const {
        int total = 0;
        for (const auto& q : questions)
            if (q.control != AskControl::File || file_answerable()) ++total;
        return total;
    }
};

struct AskAnswer {
    std::map<std::string, std::vector<std::string>> picks;
    std::map<std::string, std::string> text;
    // A file question's answer, by its key: the bytes ride the resolve
    // inline under a client-minted id (the server stages an inline answer
    // for the agent), so it is held here until Submit.
    struct File {
        std::string id;
        std::string name;
        std::string media_type;
        std::string data_b64;
        std::size_t size_bytes = 0;
    };
    std::map<std::string, File> files;
    std::map<std::string, std::string> file_refusals;  // key -> why there is none

    [[nodiscard]] bool picked(const std::string& key,
                              const std::string& value) const {
        const auto it = picks.find(key);
        if (it == picks.end()) return false;
        return std::find(it->second.begin(), it->second.end(), value) !=
               it->second.end();
    }
};

// A full session: summary + ordered transcript.
// A mid-session tuning change (the journal backend spec 115, `patch_session_options`):
// RFC 7386 per knob -- an unset outer optional leaves the knob untouched, an
// inner nullopt sends `null` (unset the session's pin, the outer layers apply
// again), a value sets it. v1 carries the `llm` concern: model and effort.
// The deployment's model menu (the journal backend `models` control command): one row
// per harness this journal server hosts, each with the models it serves the
// caller -- key, display name, the deployment default marker, the model's
// own effort menu (supported values weakest first, and the default). Advisory
// advertisement for pickers; the create/spawn gates and the gateway remain
// the enforcement. A snapshot: the client re-issues `models` to refresh.
struct ModelMenuEntry {
    std::string key;            // what a create / patch passes
    std::string name;           // what the picker shows
    bool is_default = false;    // the model the server runs when a create omits one
    std::string effort_default; // selecting it == not setting effort
    std::vector<std::string> efforts;  // weakest first
    bool fast = false;
    bool operator==(const ModelMenuEntry&) const = default;
};
struct ModelMenuHarness {
    std::string harness;  // HarnessKind token
    bool offered = true;
    bool automatic = false;
    std::vector<ModelMenuEntry> models;
    bool operator==(const ModelMenuHarness&) const = default;
};
struct ModelMenu {
    std::vector<ModelMenuHarness> harnesses;
    [[nodiscard]] bool empty() const { return harnesses.empty(); }
    [[nodiscard]] const ModelMenuHarness* row_for(std::string_view harness) const {
        for (const auto& h : harnesses)
            if (h.harness == harness) return &h;
        return nullptr;
    }
    bool operator==(const ModelMenu&) const = default;
};

// The compaction a session OWES (the journal backend WireState.pending_compaction,
// spec 314): the request no boundary has taken up yet. At most one -- a fresh
// request replaces it -- so this is a slot, not a queue. Present on the
// attach so a late-attaching client renders it without journal replay.
// This subscription's access to the session (the journal backend `hello.access`,
// SessionAccessLevel none|read|write|owner; additive and optional -- an old
// server omits it). Unknown is NOT read-only: the reference's
// `isReadOnly` is `access != nil && !allowsWrite`, fail-open, and the server
// remains the enforcer of every write.
enum class SessionAccess { Unknown, None, Read, Write, Owner };
inline SessionAccess session_access_from_wire(std::string_view token) {
    if (token == "none") return SessionAccess::None;
    if (token == "read") return SessionAccess::Read;
    if (token == "write") return SessionAccess::Write;
    if (token == "owner") return SessionAccess::Owner;
    return SessionAccess::Unknown;
}
inline bool access_is_owner(SessionAccess a) { return a == SessionAccess::Owner; }
inline bool access_is_read_only(SessionAccess a) {
    return a == SessionAccess::None || a == SessionAccess::Read;
}

struct PendingCompaction {
    std::string apply;            // after_tool_round | end_of_turn | now
    bool has_instructions = false;
    int64_t request = 0;          // the compact_requested's seq, when known
    bool operator==(const PendingCompaction&) const = default;
};

// One user gesture on "Compact now" (ClientCmd `compact`, spec 155/314).
// `apply` and `instructions` are the reference's: the default boundary is
// the live run's next tool round; instructions steer that one summary. The
// idempotency key is minted ONCE per gesture and reused for any retry of
// THAT gesture -- a retry that lands after the compaction ran would
// otherwise queue a second one for one click.
struct CompactionRequest {
    std::string apply;            // "" = the server's default (after_tool_round)
    std::string instructions;     // "" = none
    std::string idempotency_key;
    bool operator==(const CompactionRequest&) const = default;
};

struct SessionOptionsPatch {
    std::optional<std::optional<std::string>> model;
    std::optional<std::optional<std::string>> effort;
    std::optional<std::optional<int>> autocompact_pct;
    std::string selection;
    std::optional<bool> fast;
    [[nodiscard]] bool empty() const {
        return !model.has_value() && !effort.has_value() && !autocompact_pct.has_value() && selection.empty() && !fast;
    }
    static SessionOptionsPatch set_autocompact(int pct) {
        SessionOptionsPatch p;
        p.autocompact_pct = std::optional<int>{pct};
        return p;
    }
    static SessionOptionsPatch unset_autocompact() {
        SessionOptionsPatch p;
        p.autocompact_pct = std::optional<int>{};
        return p;
    }
    static SessionOptionsPatch set_model(std::string id) {
        SessionOptionsPatch p;
        p.model = std::optional<std::string>{std::move(id)};
        p.selection = "manual";
        return p;
    }
    static SessionOptionsPatch unset_model() {
        SessionOptionsPatch p;
        p.model = std::optional<std::string>{};
        return p;
    }
    static SessionOptionsPatch set_effort(std::string token) {
        SessionOptionsPatch p;
        p.effort = std::optional<std::string>{std::move(token)};
        return p;
    }
    static SessionOptionsPatch unset_effort() {
        SessionOptionsPatch p;
        p.effort = std::optional<std::string>{};
        return p;
    }
    static SessionOptionsPatch automatic() {
        SessionOptionsPatch p; p.selection="automatic";
        p.model=std::optional<std::string>{}; p.effort=std::optional<std::string>{}; return p;
    }
    static SessionOptionsPatch set_fast(bool on){SessionOptionsPatch p;p.fast=on;return p;}
    bool operator==(const SessionOptionsPatch&) const = default;
};

// What the server echoed after a patch: the session layer's COMPLETE merged
// llm tuning (not the delta), so the caller replaces what it holds.
struct SessionOptionsEcho {
    std::string model;   // "" = no model pin
    std::string effort;  // "" = no effort pin
    int autocompact_pct = 0;  // 0 = no boundary pinned on the session
};

// One message the server is holding. The snapshot carries only an 80
// character preview, so `full_text` says whether the journal row supplied
// the words themselves. An edit needs those words; seeding one from a
// preview and saving it back would truncate somebody's message.
struct QueuedInput {
    std::uint64_t input = 0;       // the user_input's seq, and the ops' handle
    std::string text;              // full words when known, else the preview
    bool full_text = false;
    Apply apply = Apply::AfterToolRound;
    std::string principal;         // PERSON_ID:<id> / USER:<name>, as served
    std::string author_id;
    std::string author_name;
    bool machine_staged = false;
    std::vector<Attachment> files;
    bool operator==(const QueuedInput&) const = default;
};

// A queued message pulled off the server while somebody edits it. The
// original words and boundary ride along because Escape owes the queue
// exactly what editing took from it, and a relaunch owes the reader the
// edit they were in the middle of.
struct HeldQueuedEdit {
    std::string session_id;
    std::uint64_t input = 0;
    std::string original;
    Apply apply = Apply::AfterToolRound;
    std::string stashed_draft;
    // The run had already read it when the removal landed, so Return
    // sends a changed edit as one new message and an unchanged one as
    // nothing at all.
    bool already_read = false;
    bool operator==(const HeldQueuedEdit&) const = default;
};

enum class QueueOpKind { Deliver, Remove, Edit };

// One person-invocable skill or workspace command, as the session's own
// catalog serves it. No body and no provenance: choosing a row sends the
// slash words as ordinary input and the server does the invoking.
struct SkillCatalogEntry {
    std::string kind;  // "skill" or "command"
    std::string name;
    std::string description;
    std::string argument_hint;
    bool operator==(const SkillCatalogEntry&) const = default;
};

struct Session {
    SessionSummary summary;
    std::vector<Message> messages;
    // Optional child workers. Empty for most sessions; the transcript panel
    // falls back to deriving steps from Tool-role messages when this is empty.
    std::vector<SubAgent> sub_agents;

    // MEMORY-LIGHT WINDOW: true when this transcript is only the NEWEST N
    // messages and OLDER messages exist that were not loaded (parsed from the
    // backend's "hasMore" flag on a ?limit=N fetch). The UI reads this to show
    // a "load older" affordance at the top; when the full transcript is loaded
    // (no limit) it is false. Defaults false so a full/mock transcript reads as
    // complete.
    bool has_more_older = false;

    // Token accounting from the backend (see ContextUsage). Left at its
    // defaults by any adapter that reports none.
    ContextUsage context;
    std::optional<SessionPlan> plan;
    // This subscription's access, from the attach (hello.access).
    SessionAccess access = SessionAccess::Unknown;
    bool can_halt = false;
    bool elements_advertised = false;
    // What this session's hello advertised, parsed once at attach, and what
    // the connection hello advertised beside it. Two tokens ride only the
    // second list, so keeping one merged set would claim an attach said
    // something it never did. Naming a token is not claiming a surface.
    bool capabilities_advertised = false;
    std::vector<std::string> capabilities;
    std::vector<std::string> connection_capabilities;
    // The element events this viewer already sent in the session, as the
    // attach reported them (instance, event, the payload's id when it named
    // one), newest last. A control answered before this attach -- on another
    // device, or before a relaunch -- reads as sent from here.
    struct ElementSendRecord {
        std::string instance;
        std::string event;
        std::string id;
        std::uint64_t revision = 0;
        bool operator==(const ElementSendRecord&) const = default;
    };
    std::vector<ElementSendRecord> element_sends;
    // The compaction owed, from the attach (see PendingCompaction).
    std::optional<PendingCompaction> pending_compaction;
    // Every idempotency key a `compact` on this session already carried ->
    // the seq of the compact_requested it named (WireState.compact_keys,
    // spec 314 FR2). A keyed retry whose original was journaled before this
    // attach is deduped server-side with NO frame; the client settles it
    // from here. Keys persist after the slot is consumed.
    std::map<std::string, int64_t> compact_keys;
    std::optional<SessionGoal> goal;
    std::vector<PendingAsk> pending_asks;

    // Which model answers this session. `requested` is the session's own pin,
    // else `harness_default` (what an unset pin falls to); `serving` is the
    // model producing the turns right now, which differs from `requested`
    // while a refusal fallback chain is live. Empty = the backend did not say.
    struct ServingModel {
        std::string harness_default;
        std::string requested;
        std::string serving;
        bool fallback = false;
        // The session's own effort pin (state.options.llm.effort, and the
        // merged options on every `options_changed`); "" = no pin, the
        // model's own default runs.
        std::string requested_effort;
        // Whether the session layer pins a model at all: `requested` copies
        // the harness default when it does not, so this is the fact a
        // "default" row needs.
        bool model_pinned = false;
        // The driver stamped at create (hello.state.harness, a HarnessKind
        // token: native / claude_code / codex / aurora_code); "" when the
        // attach did not say. Read-only for the session's whole life.
        std::string harness;
        int autocompact_pct = 0;
        std::string selection;
        bool fast = false;
    };
    ServingModel model;

    // Node ids in this session's attached set, as the attach reported them.
    std::vector<std::string> attached_nodes;

    // The server's queue, from the attach snapshot. `queue_known` separates
    // "the server holds nothing" from a backend or an old cache that never
    // said; only the first may retire a row the pane is showing.
    std::vector<QueuedInput> queue;
    bool queue_known = false;
    // The journal seq this snapshot stands at. Concurrent fetches land in
    // whatever order the network chooses, and an older one must not put a
    // delivered queue row back.
    std::uint64_t snapshot_seq = 0;
    // Inputs the journal dropped in the pages just read. A refetch needs
    // these ids, not just their absence, because its window is not proof
    // that an older row was retracted.
    std::vector<std::uint64_t> dropped_inputs;

    // --- Halt, which only an attach can see -------------------------------
    // `halted` is this session's OWN journal-folded flag. `halted_by` is a
    // SEPARATE fact -- halt CONTAINMENT, present when a halt over the ancestor
    // chain contains this session, and the server's contract calls it
    // "distinct from `halted`". A descendant therefore arrives as
    // halted:false WITH a halted_by, so `halt_contained` is what the brake
    // asks: either is enough to stop the thread.
    //
    // `halted_by` names the SESSION to resume, never a person, so it is never
    // printed where a name belongs.
    //
    // Absence clears, in both cases: the state bag replaces, and reading a
    // missing key as "unchanged" leaves a resumed thread wearing a brake it no
    // longer has.
    bool halted = false;
    bool halt_contained = false;
    std::string halted_by;
    std::string halted_reason;

    [[nodiscard]] bool halt_engaged() const {
        return halted || halt_contained;
    }
};

inline bool session_may_halt(const Session& s) {
    return s.can_halt && access_is_owner(s.access);
}

// User/account settings read back from the backend, so the app can verify it
// is set up correctly (feature #4 — "read the settings from the api"). These
// fields are backend-agnostic and OPTIONAL: an adapter fills whatever the
// configured endpoint reports and leaves the rest at defaults. `ok`
// distinguishes "fetched real settings" from a default-constructed value. On
// the real backend the endpoint is GET /whoami — {userId, bankId, counts:
// {sessions, assets, schedules, authoredSkills}} — which maps onto these
// fields; a backend with a different shape just populates a different subset.
struct UserSettings {
    bool ok = false;              // true once a real fetch populated this
    std::string user_id;          // account identity (e.g. userId)
    std::string display_name;     // the reader's name, where the backend sends one
    std::string bank_id;          // memory/bank identity (e.g. bankId)
    int64_t session_count = -1;   // counts.sessions   (-1 = unknown)
    int64_t asset_count = -1;     // counts.assets
    int64_t schedule_count = -1;  // counts.schedules
    int64_t skill_count = -1;     // counts.authoredSkills
    // The model's context window, in tokens, when the backend reports one.
    // Nothing this repo talks to reports it, and the context meter no longer
    // reads it: the meter's denominator is the COMPACTION BUDGET (see
    // ContextUsage), because the budget is what summarises a thread, and the
    // window is trivia beside that. Kept because the settings screen shows
    // whatever the backend sends.
    int64_t context_window_tokens = -1;
    // Raw JSON of the settings response, verbatim, for the settings screen to
    // show / debug the exact backend payload without re-fetching.
    std::string raw_json;
};

// Result of a fetch. `ok == false` carries a human-readable error in `error`.
// `refused` is the server answering no about the thing itself (an error frame
// to an attach), as opposed to a transport that never answered: the first is
// a fact about the thread and the list should say so, the second is weather.
struct InboxStateRead {
    int http_status = 0;
    std::string body;
    bool signed_out = false;
};

struct InboxStateWrite {
    int http_status = 0;
    std::string body;
};

template <typename T>
struct Result {
    bool ok = false;
    T value{};
    std::string error;
    bool refused = false;

    static Result success(T v) { return Result{true, std::move(v), "", false}; }
    static Result failure(std::string e) {
        return Result{false, T{}, std::move(e), false};
    }
    static Result refusal(std::string e) {
        return Result{false, T{}, std::move(e), true};
    }
};

// Started by an automation rather than a person (the reference's
// AutomationOrigin, a port of the web's automationOrigin.ts). A reserved
// machine-run name decides first, then a human-set title exempts, then the
// origin: `the server` (and `automation`, its canonical spelling) is the
// one automation origin -- MEDI and Butterfly fire unattended under it -- and
// it is also what a person's own chat in a Space carries, which
// `title_is_human` separates. A row with no recorded origin is never an
// automation. The rule itself lives in core/session_origin.h.
inline bool is_automation_born(const SessionSummary& s) {
    return origin::is_automation_born(s.origin_application, s.title, s.title_is_human);
}

}  // namespace api
