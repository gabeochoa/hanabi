#include "issue_runner.h"
#include "create_title.h"
#include "pins_wire.h"
#include "element_table.h"
#include "element_kinds.h"
#include "journal_client.h"
#include "catalog_packed.h"
#include "resume_paging.h"
#include "wire_clock.h"
#include "disk_cache.h"
#include "inbox_state_wire.h"
#include "attachments.h"
#include "upload_post.h"
#include "element_events.h"
#include "element_rows.h"
#include "tool_kinds.h"
#include "wire_envelope.h"
#include "wire_names.h"
#include "wire_vocabulary.h"
#include "wake_detail.h"
#include "live_socket_policy.h"
#include "stream_budget.h"
#include "notice_kinds.h"
#include "../search/message_index.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <functional>
#include <condition_variable>
#include <ctime>
#include <limits>
#include <vector>
#include <mutex>
#include <future>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>
#include <string>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <string_view>
#include <cstdio>
#include <random>
#include <thread>
#include <unordered_set>

#ifdef HANABI_ENABLE_TLS
#define CPPHTTPLIB_OPENSSL_SUPPORT
#endif
#include "../util/no_sigpipe.h"
#include "../util/send_diag.h"
#include <httplib.h>

#include "../../vendor/nlohmann/json.hpp"
#include "../ws_socket.h"

namespace api {
namespace {

using json = nlohmann::json;

// A list of 2000+ sessions is over a megabyte, and the mint plus upgrade is a
// couple of round trips before that. Generous, but bounded: a hung socket must
// not hang the loader thread forever.
constexpr int kReplyTimeoutSecs = 30;
constexpr int kForkTimeoutSecs = 60;

constexpr int kProbeHelloTimeoutSecs = 8;
constexpr int kChildProbeRetrySecs = 30;
// The local round-trip test proves a failed probe goes quiet and then
// retries, and it used to prove it by sleeping the real 31 seconds --
// most of that test's wall clock, paid three times over by the
// attachment gate. The duration is the one thing the test may shorten;
// unset, it's the product's.
std::chrono::milliseconds child_probe_retry() {
    const char* v = std::getenv("HANABI_CHILD_PROBE_RETRY_MS");
    if (v != nullptr && *v != '\0') {
        const long ms = std::atol(v);
        if (ms > 0) return std::chrono::milliseconds(ms);
    }
    return std::chrono::seconds(kChildProbeRetrySecs);
}
constexpr int kChildProbeBudgetSecs = 16;
constexpr int kOwnSettleTimeoutSecs = 30;
constexpr int kChildSettleTimeoutSecs = 45;

// A turn is bounded by SILENCE, not by total time: tool rounds and model calls
// legitimately take minutes, but a socket that has said nothing for this long
// has stopped talking to us.
constexpr int kTurnIdleTimeoutSecs = 120;

// nlohmann's .value() falls back only when the key is ABSENT -- a key present
// and null throws type_error.302. Real data is full of nulls (40 of 2066
// sessions have title:null), so every read goes through these instead. Found
// the hard way: the first live run died on session number who-knows-what.
std::string str_or(const json& j, const char* key, const std::string& dflt) {
    if (!j.is_object() || !j.contains(key)) return dflt;
    const json& v = j.at(key);
    return v.is_string() ? v.get<std::string>() : dflt;
}

int64_t int_or(const json& j, const char* key, int64_t dflt) {
    if (!j.is_object() || !j.contains(key)) return dflt;
    const json& v = j.at(key);
    return v.is_number_integer() ? v.get<int64_t>() : dflt;
}

bool bool_or(const json& j, const char* key, bool dflt) {
    if (!j.is_object() || !j.contains(key)) return dflt;
    const json& v = j.at(key);
    return v.is_boolean() ? v.get<bool>() : dflt;
}

const json& obj_at(const json& j, const char* key) {
    static const json kEmpty = json::object();
    if (!j.is_object() || !j.contains(key) || !j.at(key).is_object())
        return kEmpty;
    return j.at(key);
}

// round_trip's Waiter takes the first message and stops. attach+page needs two
// replies in order on the same socket, so this one queues everything and lets
// the caller wait for a named type -- the protocol has no request ids for
// these commands, so "the next reply of type X" is the only correlation there
// is (and why one request per type may be outstanding at a time).
wire_names::Vocabulary vocabulary(const journal::AuthConfig& cfg) {
    return {cfg.wire_names, cfg.wire_aliases, cfg.wire_prefixes,
            cfg.wire_tokens};
}

struct FrameQueue {
    std::mutex m;
    std::condition_variable cv;
    std::vector<std::string> frames;
    std::string closed_reason;
    bool closed = false;
    // Zero on command connections. Held feeds set the limit, because their
    // frames are recoverable through a redial and a catch-up read.
    stream_budget::HeldBacklog backlog;

    void push(std::string f) {
        std::lock_guard<std::mutex> lock(m);
        if (closed) return;
        if (!backlog.admit(f.size())) {
            closed = true;
            closed_reason =
                "stream budget exceeded; reconnecting to catch up";
            cv.notify_all();
            return;
        }
        frames.push_back(std::move(f));
        cv.notify_all();
    }
    bool budget_overflowed() {
        std::lock_guard<std::mutex> lock(m);
        return backlog.overflowed;
    }
    void close(std::string reason) {
        std::lock_guard<std::mutex> lock(m);
        if (closed) return;
        closed = true;
        closed_reason = std::move(reason);
        cv.notify_all();
    }
    // The connection hello's capability tokens, when the dial's ask was
    // answered. Held here because the queue is the only thing that sees
    // every envelope; the labels are recorded for the drift log, never
    // treated as permission for a verb this client does not send.
    std::vector<std::string> connection_capabilities;
    bool connection_hello_seen = false;
    std::string app_id_state;
    wire_names::Vocabulary vocab;  // the endpoint vocabulary, set at dial time

    // One deliverable message off the queue, with the lock held. The
    // connection hello is recorded and skipped, and a `detached` on the
    // session subscription closes the queue the way the transport closing
    // would -- after handing over its coded error first, when it has one.
    // Nothing deliverable is a discarded json, which the callers tell apart
    // from a close by asking is_closed().
    json take_locked() {
        // A held socket lives for hours; the strings it already handed
        // over must not. Compaction only when the cursor has caught up,
        // so a burst still being read keeps its indices.
        if (next_ >= 1024 && next_ == frames.size()) {
            frames.clear();
            next_ = 0;
        }
        while (next_ < frames.size()) {
            // Translate before classifying, not after: the connection
            // hello and a detach are decided by their type and reason,
            // and a deployment that spells either differently would
            // otherwise have both handed to a reader waiting for a turn.
            std::string frame = std::move(frames[next_++]);
            backlog.took(frame.size());
            json root = json::parse(frame, nullptr, false);
            frame.clear();
            frame.shrink_to_fit();
            if (!vocab.empty() && root.is_object() && root.contains("msg") &&
                root.at("msg").is_object())
                root["msg"] = wire_names::inbound(std::move(root["msg"]), vocab);
            wire_envelope::Envelope env = wire_envelope::read_root(root);
            switch (env.kind) {
                case wire_envelope::Kind::ConnectionHello:
                    connection_capabilities = std::move(env.capabilities);
                    app_id_state = std::move(env.app_id_state);
                    connection_hello_seen = true;
                    wire::note_connection_capabilities(connection_capabilities);
                    continue;
                case wire_envelope::Kind::Detached:
                    if (!closed) {
                        closed = true;
                        closed_reason = env.closed_reason;
                    }
                    if (env.msg.is_object()) return env.msg;
                    return json(json::value_t::discarded);
                case wire_envelope::Kind::Message:
                    return wire_envelope::explain_error(std::move(env.msg),
                                                        app_id_state);
                case wire_envelope::Kind::Dropped:
                    continue;
            }
        }
        return json(json::value_t::discarded);
    }

    // Next queued message of ANY type, for reading a turn out frame by frame.
    // Returns a discarded json when nothing arrives before `deadline`.
    json wait_for_next(std::chrono::steady_clock::time_point deadline) {
        std::unique_lock<std::mutex> lock(m);
        for (;;) {
            json msg = take_locked();
            if (!msg.is_discarded()) return msg;
            if (closed) return json(json::value_t::discarded);
            if (cv.wait_until(lock, deadline) == std::cv_status::timeout &&
                next_ >= frames.size())
                return json(json::value_t::discarded);
        }
    }
    bool is_closed() {
        std::lock_guard<std::mutex> lock(m);
        return closed;
    }
    std::string why_closed() {
        std::lock_guard<std::mutex> lock(m);
        return closed_reason;
    }
    std::string closed_note(const std::string& if_open) {
        std::lock_guard<std::mutex> lock(m);
        return closed ? closed_reason : if_open;
    }

    size_t next_ = 0;  // read cursor for wait_for_next

    // Next queued message whose msg.type == want, waiting up to timeout.
    // Returns the msg object, or a discarded json on timeout/close.
    json wait_for_type(const std::string& want, int timeout_secs) {
        std::unique_lock<std::mutex> lock(m);
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(timeout_secs);
        for (;;) {
            while (next_ < frames.size()) {
                const json msg = take_locked();
                if (msg.is_discarded()) break;  // a detach closed the queue
                const std::string t = str_or(msg, "type", "");
                if (t == "error") return msg;  // surfaced by the caller
                if (t == want) return msg;
            }
            if (closed) return json(json::value_t::discarded);
            if (cv.wait_until(lock, deadline) == std::cv_status::timeout &&
                next_ >= frames.size())
                return json(json::value_t::discarded);
        }
    }
};

void fq_text_cb(void* user, const char* text, size_t len) {
    static_cast<FrameQueue*>(user)->push(std::string(text, len));
}
void fq_close_cb(void* user, const char* reason) {
    static_cast<FrameQueue*>(user)->close(reason != nullptr ? reason : "closed");
}

// The one way this client dials the chat socket. Every command opens its own
// connection, and fourteen copies of the config meant fourteen chances for
// a dial to keep an old shape -- the multiplexed marker and the client
// declaration live in the URL (journal_auth.h), the User-Agent goes on
// the upgrade here, and no caller can send one without the other.
ws_conn* open_chat_socket(const journal::AuthConfig& cfg,
                          const std::string& url,
                          const std::shared_ptr<FrameQueue>& q) {
    q->vocab = vocabulary(cfg);
    const std::string agent = journal::user_agent();
    const char* keys[] = {"User-Agent"};
    const char* values[] = {agent.c_str()};
    ws_config wc{};
    wc.url = url.c_str();
    wc.proxy_host = cfg.proxy_host.c_str();
    wc.proxy_port = cfg.proxy_port;
    wc.header_keys = keys;
    wc.header_values = values;
    wc.header_count = 1;
    wc.on_text = fq_text_cb;
    wc.on_close = fq_close_cb;
    wc.user = q.get();
    return ws_open_owned(&wc, q);  // the seam copies the headers
}

double steady_secs() {
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Jitter in [lo, hi], from one process-wide source. A dropped journal server
// wakes every client at once; the jitter is what keeps their redials from
// arriving as one herd.
double jitter_between(double lo, double hi) {
    static std::mutex mu;
    static std::mt19937 rng{std::random_device{}()};
    std::lock_guard<std::mutex> lock(mu);
    return std::uniform_real_distribution<double>(lo, hi)(rng);
}

// Every command leaves through here, so the endpoint's vocabulary can't
// apply to the frames coming back and miss the ones going out -- a
// container namespace or a model the server spells differently has to
// travel in its spelling, or the echo this client waits for never comes.
bool send_wire(ws_conn* conn, const FrameQueue& q, const std::string& text) {
    const std::string wire = wire_names::outbound_text(text, q.vocab);
    return ws_send_text(conn, wire.data(), wire.size());
}
bool send_envelope(ws_conn* conn, const FrameQueue& q, int sub, json payload) {
    return send_wire(conn, q,
                     json{{"sub", sub}, {"payload", std::move(payload)}}.dump());
}

json credential_auth(const journal::AuthConfig& cfg, const std::string& token) {
    return json{{cfg.credential_kind, {{"payload", token}}}};
}

// Every HTTP call to the socket host or its web companion carries the same
// app identity the dial does, the way the reference sends it. One helper,
// because a few routes had it and the events, message, artifact, inbox
// read and memory routes did not.
void add_app_id_header(httplib::Headers& headers,
                       const journal::AuthConfig& cfg) {
    if (const std::string id = journal::configured_app_id(cfg); !id.empty())
        headers.emplace(cfg.app_id_header, id);
}

// One short-lived attached connection for a verb that waits for its own
// durable echo. The older verbs each grew this dance inline; the queue,
// the catalog and the mode switch don't need three more copies of it.
struct Attached {
    std::shared_ptr<FrameQueue> q;
    ws_conn* conn = nullptr;
    json hello;
    std::string error;
    ~Attached() { if (conn != nullptr) ws_close(conn); }
    Attached() = default;
    Attached(const Attached&) = delete;
    Attached& operator=(const Attached&) = delete;
    bool send(json payload) { return conn != nullptr && send_envelope(conn, *q, 1, std::move(payload)); }
};

std::unique_ptr<Attached> open_attached(const journal::AuthConfig& cfg,
                                        const std::string& token,
                                        const std::string& session_id) {
    auto out = std::make_unique<Attached>();
    out->q = std::make_shared<FrameQueue>();
    const std::string url = ws_chat_url(cfg);
    out->conn = open_chat_socket(cfg, url, out->q);
    if (out->conn == nullptr) { out->error = "could not parse " + url; return out; }
    if (!out->send(json{{"cmd", "attach"}, {"session_id", session_id},
                        {"auth", credential_auth(cfg, token)}})) {
        out->error = "socket closed before attach was sent";
        return out;
    }
    out->hello = out->q->wait_for_type("hello", kReplyTimeoutSecs);
    if (out->hello.is_discarded())
        out->error = "no hello for " + session_id + " (" + out->q->why_closed() + ")";
    else if (str_or(out->hello, "type", "") == "error")
        out->error = "attach refused: " + str_or(out->hello, "message", "(no message)");
    return out;
}

// Wait for one durable event past the hello's boundary that `matches`
// claims, or the server's refusal. Silence is unconfirmed, never success.
template <class Matches>
std::string await_event(Attached& a, int seconds, Matches&& matches,
                        bool* refused = nullptr) {
    const int64_t boundary = int_or(a.hello, "boundary", 0);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    for (;;) {
        const json msg = a.q->wait_for_next(deadline);
        if (msg.is_discarded()) return a.q->closed_note("sent, not confirmed");
        if (str_or(msg, "type", "") == "error") {
            if (refused != nullptr) *refused = true;
            return str_or(msg, "message", "the server refused it");
        }
        if (str_or(msg, "type", "") != "frame" || str_or(msg, "frame", "") != "durable" ||
            int_or(msg, "seq", 0) <= boundary)
            continue;
        if (matches(msg, obj_at(msg, "event"))) return "";
    }
}

// A tool's `input` is a JSON STRING of the tool's own argument object. Showing
// it raw puts {"command": "ls -l"} in the transcript where `ls -l` belongs.
// The tool-kind registry knows which argument IS the call for each kind.
std::string readable_tool_input(const std::string& tool, const std::string& raw) {
    return tool_kinds::headline(tool_kinds::classify(tool), raw);
}

// `list` sorts newest-first by last_seq. There is no timestamp on the wire
// (see the note in list_sessions), so sequence is the only recency signal.
bool by_last_seq_desc(const json& a, const json& b) {
    return int_or(a, "last_seq", 0) > int_or(b, "last_seq", 0);
}

// The server reports two overlapping notions of "how is this session doing":
// a coarse resolved_status/running, and an optional richer `status` bag that
// carries the model's own read. Prefer the rich one where present.
void apply_state(const json& s, SessionSummary& out) {
    const bool running = bool_or(s, "running", false);
    // A question really parked here, apart from what the run's testimony
    // says. The attach greeting carries both ask lists; a catalog row may
    // carry either one. Absence teaches nothing -- most rows can't know --
    // so only a list that's actually present speaks, empty included.
    {
        bool spoke = false, asking = false;
        for (const char* key : {"pending_elicitations",
                                "child_pending_elicitations"}) {
            if (!s.is_object() || !s.contains(key) || !s.at(key).is_array())
                continue;
            spoke = true;
            asking = asking || !s.at(key).empty();
        }
        if (spoke) out.asking = asking;
    }

    // status: {state, subject, headline, attention, updated_seq}. This is the
    // server-side attention signal hanabi has been asking its other backend
    // for — believe it over any client-side guess.
    const json& st = obj_at(s, "status");
    if (!st.empty()) {
        const std::string state = str_or(st, "state", "");
        const std::string attention = str_or(st, "attention", "");
        out.preview = str_or(st, "headline", "");

        if (state == "blocked") {
            out.state = ThreadState::Attention;
            out.tag = ThreadTag::Blocked;
        } else if (state == "waiting") {
            // `waiting` and `blocked` are two different asks and used to wear
            // one tag: a thread waiting for an ANSWER read as a thread whose
            // run is blocked. Both still want the reader -- they stay in the
            // Blocked smart view together -- but the mark now says which.
            out.state = ThreadState::Attention;
            out.tag = attention == "review" ? ThreadTag::Review
                                            : ThreadTag::Waiting;
        } else if (state == "failed") {
            // The fifth state this bag can carry, and the one hanabi used to
            // drop on the floor: with no branch here a failed session fell
            // through to the resolved_status fallback below and came back as
            // Ready — a dead run presented as an asset waiting to be reviewed.
            out.state = ThreadState::Attention;
            out.tag = ThreadTag::Failed;
        } else if (state == "working") {
            // "working" is the agent's TESTIMONY; `running` is whether a run is
            // actually live. They are different facts and the row draws them
            // differently (a spinner only for the live one), so believe both
            // rather than promoting every "working" to a live run.
            out.state = running ? ThreadState::Running : ThreadState::Working;
        } else if (state == "done") {
            // "done" plus an explicit review request is the one case where a
            // finished thread still wants the reader.
            out.state = attention == "review" ? ThreadState::Attention
                                              : ThreadState::Ready;
            out.tag = attention == "review" ? ThreadTag::Review : ThreadTag::Done;
        }
        out.status = state;
        if (!attention.empty() && attention != "review" &&
            attention != "none")
            wire::note_drift("attention_state", attention);
        if (out.state != ThreadState::Unknown) return;
        if (!state.empty()) {
            // A state a newer server named. Running is a separate fact this
            // build does know, so it still speaks; everything else stays
            // unknown instead of falling through to Ready, which presented
            // whatever the new state means as work waiting to be reviewed.
            wire::note_drift("thread_state", state);
            if (running) out.state = ThreadState::Running;
            return;
        }
    }

    if (running) {
        out.state = ThreadState::Running;
        out.status = "active";
        return;
    }
    const std::string kind = str_or(obj_at(s, "resolved_status"), "kind", "");
    if (kind == "idle") {
        out.state = ThreadState::Parked;
        out.status = "idle";
    } else if (kind.empty() || kind == "outcome") {
        out.state = ThreadState::Ready;
        out.status = "idle";
        if (str_or(obj_at(s, "last_outcome"), "outcome", "") == "completed")
            out.tag = ThreadTag::Done;
    } else {
        wire::note_drift("resolved_status", kind);
        out.status = kind;
    }
}

// `frozen` -> the summary's freeze, from a summary row or an attach state.
//
// FAIL CLOSED: the PRESENCE of the object is the brake. `by` and `reason` are
// display metadata, and a server that sends `{}` or omits `by` has still said
// this session is frozen -- treating that as unfrozen would let the composer
// accept a message nothing will ever answer, which is the one failure this
// exists to prevent. Absence, and only absence, means not frozen.
void apply_frozen_from(const json& src, SessionSummary& sum) {
    if (!src.is_object() || !src.contains("frozen") ||
        src.at("frozen").is_null()) {
        sum.frozen = false;
        sum.frozen_by.clear();
        sum.frozen_reason.clear();
        return;
    }
    const json& frozen = src.at("frozen");
    sum.frozen = true;
    sum.frozen_by = str_or(frozen, "by", "");
    sum.frozen_reason = str_or(frozen, "reason", "");
}

// `control_modes` from a catalog row or an attach state. Absence teaches
// nothing and leaves whatever the summary already held; a present array of
// strings replaces it whole, empty included; anything else present is
// unreadable, which storage refuses rather than reads as Standard.
void apply_control_modes_from(const json& src, SessionSummary& sum) {
    if (!src.is_object() || !src.contains("control_modes")) return;
    const json& modes = src.at("control_modes");
    if (!modes.is_array()) {
        sum.control_modes.reset();
        sum.control_modes_unreadable = true;
        return;
    }
    std::vector<std::string> out;
    for (const json& mode : modes) {
        if (!mode.is_string()) {
            sum.control_modes.reset();
            sum.control_modes_unreadable = true;
            return;
        }
        out.push_back(mode.get<std::string>());
    }
    sum.control_modes = std::move(out);
    sum.control_modes_unreadable = false;
}

// A modes fact as a stream event carries it, or "" when the source said
// nothing. `key` is `control_modes` on a state and `to` on the change
// event, whose set is complete and therefore replaces.
std::string control_modes_payload(const json& src, const char* key) {
    if (!src.is_object() || !src.contains(key)) return {};
    SessionSummary probe;
    json wrapped = json::object();
    wrapped["control_modes"] = src.at(key);
    apply_control_modes_from(wrapped, probe);
    if (probe.control_modes_unreadable) return json{{"unreadable", true}}.dump();
    return json{{"to", *probe.control_modes}}.dump();
}

SessionSummary summary_from_row(const json& s) {
    SessionSummary sum;
    sum.id = str_or(s, "session_id", "");
    if (sum.id.empty()) return sum;
    sum.title_is_human = s.contains("title_is_human") && s["title_is_human"].is_boolean() &&
                         s["title_is_human"].get<bool>();
    // The reference's ThreadTitle.named ladder (iss-xxxx): a human title,
    // then a stored title that is not the create-time placeholder, then
    // the agent's subject, then its headline. Before this the stored title
    // was taken as-is, so a row the web created untitled drew the literal
    // placeholder "New session" here, and a server-generated title
    // arriving in `title` was adopted only because nothing filtered it --
    // the ladder is what makes that adoption the rule rather than luck.
    sum.title = api::create_title::named_title(
        str_or(s, "title", ""), sum.title_is_human,
        str_or(obj_at(s, "status"), "subject", ""),
        str_or(obj_at(s, "status"), "headline", ""));
    if (sum.title.empty()) sum.title = "(untitled)";
    const std::string workspace = str_or(s, "workspace", "");
    sum.folder = workspace.find(sum.id) == std::string::npos ? workspace : "";
    sum.parent_id = str_or(s, "parent", "");
    sum.forked_from = str_or(obj_at(s, "forked_from"), "session_id", "");
    sum.origin_application = str_or(s, "origin_application", "");
    sum.last_seq = int_or(s, "last_seq", 0);
    if (s.contains("attached_nodes") && s["attached_nodes"].is_array())
        for (const json& n : s["attached_nodes"])
            if (n.is_string()) sum.attached_nodes.push_back(n.get<std::string>());
    // `frozen` and `archived_at_unix_ms` are summary-row keys
    // (`WireSessionSummary`), which is what lets the list mark them without
    // attaching.
    apply_frozen_from(s, sum);
    apply_control_modes_from(s, sum);
    sum.hidden = bool_or(s, "hidden", false);
    sum.server_archived_at_ms = int_or(s, "archived_at_unix_ms", 0);
    sum.last_event_unix_ms = wire_clock::read_event_ms(s);
    sum.last_run_complete_unix_ms = wire_clock::read_run_complete_ms(s);
    // A fleet row carries a real clock, which is the whole reason the
    // reference prefers it over `list`: `last_seq` is a per-session journal
    // position, so a chatty old session outranks a quiet new one.
    if (sum.last_event_unix_ms) sum.updated_at = *sum.last_event_unix_ms / 1000;
    // `tree`, when the server sent a readable set. The parked count rides
    // one level down in `descendants.parked`; a top-level reading finds
    // nothing there, which is exactly how the reference lost it first.
    // Counts must be whole, non-negative and consistent, or the set is
    // unknown rather than half-believed.
    {
        const auto count = [](const json& j, const char* key) -> std::optional<int> {
            if (!j.is_object() || !j.contains(key)) return std::nullopt;
            const json& v = j.at(key);
            if (v.is_number_unsigned() && v.get<std::uint64_t>() <= 100000000)
                return static_cast<int>(v.get<std::uint64_t>());
            if (v.is_number_integer() && v.get<std::int64_t>() >= 0 &&
                v.get<std::int64_t>() <= 100000000)
                return static_cast<int>(v.get<std::int64_t>());
            return std::nullopt;
        };
        const json& tree = obj_at(s, "tree");
        const auto working = count(tree, "working_descendants");
        const auto total = count(tree, "tree_working");
        if (!str_or(tree, "root", "").empty() && working && total &&
            *working <= *total) {
            sum.working_descendants = working;
            auto parked = count(obj_at(tree, "descendants"), "parked");
            if (!parked) parked = count(tree, "parked_descendants");
            if (parked && *parked <= *working) sum.parked_descendants = parked;
            sum.parked_wait = str_or(tree, "parked_wait", "");
            if (sum.parked_wait.find_first_not_of(" \t\r\n") ==
                std::string::npos)
                sum.parked_wait.clear();
            sum.parked_since_unix_ms =
                wire_clock::read_ms(tree, "parked_since_unix_ms");
        }
    }
    apply_state(s, sum);
    return sum;
}



// state bag is a snapshot, so a key that stopped being sent means the brake
// was lifted, not that it should be kept.
//
//   halted     = bool, skip-if-false. The session's OWN journal-folded flag.
//   halted_by  = { by, reason }, skip-if-none. Halt CONTAINMENT, a separate
//                fact: it is present when a halt over this session's ancestor
//                chain contains it, and the server's own contract calls it
//                "distinct from `halted`, the exact journal-folded own flag".
//                So a descendant can arrive as halted:false WITH a halted_by,
//                and reading the containment only when the own flag is set
//                would leave that thread unbraked. `by` names the SESSION to
//                resume -- never a person.
//   channel_replies_paused = bool, skip-if-false. A `WireState` key with no
//                summary-row equivalent, so an attach is the only place this
//                client can learn it.
//   frozen     = { by, reason }, skip-if-none. Rides the summary row AND the
//                attach greeting; read here too so a freeze that landed after
//                the last catalog poll brakes the composer immediately rather
//                than at the next refresh.
void apply_brakes_from_state(const json& state, Session& out) {
    out.summary.replies_paused =
        bool_or(state, "channel_replies_paused", false);
    out.halted = bool_or(state, "halted", false);
    // Independent of `halted`, and cleared only by ABSENCE.
    if (state.is_object() && state.contains("halted_by")) {
        const json& by = obj_at(state, "halted_by");
        out.halted_by = str_or(by, "by", "");
        out.halted_reason = str_or(by, "reason", "");
        out.halt_contained = true;
    } else {
        out.halted_by.clear();
        out.halted_reason.clear();
        out.halt_contained = false;
    }
    apply_frozen_from(state, out.summary);
    apply_control_modes_from(state, out.summary);
}

// hello.state.tokens -> ContextUsage.
//
//   tokens.context   = { budget, window }
//   tokens.occupancy = { tokens, basis, stale, anchor_seq }
//
// budget is the denominator: it is what triggers compaction, and compaction is
// the consequence the reader cares about. window is read past deliberately.
//
// stale arrives as 0/1 on this wire but is a boolean in spirit, so both
// spellings are accepted rather than one of them silently reading as "fresh".
ContextUsage context_usage_from_state(const json& state) {
    ContextUsage out;
    const json& tokens = obj_at(state, "tokens");
    if (tokens.empty()) return out;

    out.budget_tokens = int_or(obj_at(tokens, "context"), "budget", -1);

    const json& occupancy = obj_at(tokens, "occupancy");
    out.used_tokens = int_or(occupancy, "tokens", -1);
    out.stale = bool_or(occupancy, "stale", false) ||
                int_or(occupancy, "stale", 0) != 0;

    // The wider spec-081 vocabulary, each key additive on the wire: absent
    // stays -1 ("the server did not say"), never zero-filled.
    out.input_durable = int_or(tokens, "input_durable", -1);
    out.output_durable = int_or(tokens, "output_durable", -1);
    out.cache_read_durable = int_or(tokens, "cache_read_durable", -1);
    out.cache_creation_durable = int_or(tokens, "cache_creation_durable", -1);
    const json& last = obj_at(tokens, "last_call");
    if (last.is_object()) {
        out.last_call_input = int_or(last, "input", -1);
        out.last_call_output = int_or(last, "output", -1);
        out.last_call_cache_read = int_or(last, "cache_read", -1);
        out.last_call_cache_creation = int_or(last, "cache_creation", -1);
    }
    const json& compaction = obj_at(tokens, "last_compaction");
    if (compaction.is_object()) {
        // CompactionMetrics: estimated_tokens_before / estimated_tokens_after
        // (the server's own estimates, labelled so on screen).
        out.last_compaction_before = int_or(compaction, "estimated_tokens_before", -1);
        out.last_compaction_after = int_or(compaction, "estimated_tokens_after", -1);
    }
    out.children_input = int_or(tokens, "children_input", -1);
    out.children_output = int_or(tokens, "children_output", -1);
    return out;
}

}  // namespace

JournalClient::JournalClient(journal::AuthConfig cfg)
    : auth_(cfg), web_auth_(cfg.web_auth()) {}

JournalClient::JournalClient(journal::AuthConfig cfg,
                                   journal::Token token)
    : auth_(cfg, std::move(token)), web_auth_(cfg.web_auth()) {}

void JournalClient::seed_web_token(journal::Token token) {
    web_auth_.seed(std::move(token));
}

namespace {

bool looks_signed_out(const httplib::Response& r) {
    if (r.status >= 300 && r.status < 400) return true;
    const std::string ct = r.get_header_value("Content-Type");
    return ct.rfind("text/html", 0) == 0;
}

}  // namespace

Result<InboxStateRead> JournalClient::read_inbox_state() {
    if (!supports_inbox_state())
        return Result<InboxStateRead>::failure("inbox state is not addressable from this journal server");
    const auto& cfg = web_auth_.config();
    std::string auth_error;
    const auto token = web_auth_.get(&auth_error);
    if (token.empty()) return Result<InboxStateRead>::failure(auth_error);
    httplib::Client client(("http://" + cfg.host).c_str());
    hanabi::net::no_sigpipe(client);
    if (!cfg.proxy_host.empty() && cfg.proxy_port > 0)
        client.set_proxy(cfg.proxy_host.c_str(), cfg.proxy_port);
    client.set_follow_location(false);
    client.set_connection_timeout(5, 0);
    client.set_read_timeout(20, 0);
    httplib::Headers headers{
        {"Cookie", cfg.auth_cookie + "=" + token.value},
        {"Accept", "application/json"}};
    add_app_id_header(headers, cfg);
    auto res = client.Get(inbox_state::kRoutePath, headers);
    if (!res) return Result<InboxStateRead>::failure("inbox state unreachable: " + httplib::to_string(res.error()));
    InboxStateRead out;
    out.http_status = res->status;
    out.body = wire_names::inbound_text(res->body, vocabulary(cfg));
    out.signed_out = looks_signed_out(*res);
    if (res->status == 401 || res->status == 403) {
        web_auth_.invalidate();
        out.signed_out = true;
    }
    if (res->status != 200)
        return Result<InboxStateRead>{false, std::move(out),
                                      "inbox state HTTP " + std::to_string(res->status), false};
    return Result<InboxStateRead>::success(std::move(out));
}

Result<InboxStateWrite> JournalClient::write_read(const std::string& session_id) {
    inbox_state::Patch patch;
    patch.read = true;
    return post_inbox_patch(session_id, patch, "read");
}

Result<InboxStateWrite> JournalClient::write_unread(const std::string& session_id) {
    inbox_state::Patch patch;
    patch.read = false;
    return post_inbox_patch(session_id, patch, "unread");
}

Result<InboxStateWrite> JournalClient::write_snooze(const std::string& session_id,
                                                       std::optional<int64_t> snoozed_until_sec) {
    inbox_state::Patch patch;
    patch.snoozed_until = std::optional<std::optional<int64_t>>{snoozed_until_sec};
    return post_inbox_patch(session_id, patch, "snooze");
}

Result<InboxStateWrite> JournalClient::post_inbox_patch(const std::string& session_id,
                                                           const inbox_state::Patch& patch,
                                                           const char* what) {
    if (!supports_inbox_state())
        return Result<InboxStateWrite>::failure("inbox state is not addressable from this journal server");
    const auto body = inbox_state::body_for(session_id, patch);
    if (!body) return Result<InboxStateWrite>::failure("the session id is not one the inbox accepts");
    const auto& cfg = web_auth_.config();
    std::string auth_error;
    const auto token = web_auth_.get(&auth_error);
    if (token.empty()) return Result<InboxStateWrite>::failure(auth_error);
    httplib::Client client(("http://" + cfg.host).c_str());
    hanabi::net::no_sigpipe(client);
    if (!cfg.proxy_host.empty() && cfg.proxy_port > 0)
        client.set_proxy(cfg.proxy_host.c_str(), cfg.proxy_port);
    client.set_follow_location(false);
    client.set_connection_timeout(5, 0);
    client.set_read_timeout(20, 0);
    httplib::Headers headers{
        {"Cookie", cfg.auth_cookie + "=" + token.value},
        {cfg.csrf_header, inbox_state::kCsrfHeaderValue},
        {"Accept", "application/json"}};
    add_app_id_header(headers, cfg);
    auto res = client.Post(inbox_state::kRoutePath, headers,
                           wire_names::outbound_text(*body, vocabulary(cfg)),
                           "application/json");
    if (!res) return Result<InboxStateWrite>::failure("inbox state unreachable: " + httplib::to_string(res.error()));
    InboxStateWrite out;
    out.http_status = res->status;
    out.body = wire_names::inbound_text(res->body, vocabulary(cfg));
    if (res->status == 401 || res->status == 403) web_auth_.invalidate();
    if (res->status != 200)
        return Result<InboxStateWrite>{false, std::move(out),
                                       std::string(what) + " write HTTP " + std::to_string(res->status), false};
    return Result<InboxStateWrite>::success(std::move(out));
}

bool JournalClient::memory_post(const std::string& generic_body, const char* generic_field,
                                   nlohmann::json* out, std::string* error) {
    if (!supports_memory()) {
        *error = "Agent memory is not reachable from this journal server.";
        return false;
    }
    const auto& cfg = web_auth_.config();
    // The one GraphQL door, so the one place a deployment's spellings
    // are applied: document, variables and root field on the way out,
    // and the answer's keys back to Hanabi's names on the way in.
    const std::string body =
        wire_names::graphql_body(generic_body, vocabulary(cfg), cfg.wire_queries);
    std::string field_name;
    const char* field = generic_field;
    if (generic_field != nullptr) {
        const auto it = cfg.wire_names.find(generic_field);
        if (it != cfg.wire_names.end()) { field_name = it->second; field = field_name.c_str(); }
    }
    std::string auth_error;
    const auto token = web_auth_.get(&auth_error);
    if (token.empty()) {
        *error = auth_error;
        return false;
    }
    httplib::Client client(("http://" + cfg.host).c_str());
    hanabi::net::no_sigpipe(client);
    if (!cfg.proxy_host.empty() && cfg.proxy_port > 0)
        client.set_proxy(cfg.proxy_host.c_str(), cfg.proxy_port);
    client.set_follow_location(false);
    client.set_connection_timeout(5, 0);
    client.set_read_timeout(30, 0);
    httplib::Headers headers{
        {"Cookie", cfg.auth_cookie + "=" + token.value},
        {"Accept", "application/json"}};
    add_app_id_header(headers, cfg);
    auto res = client.Post(memory::kRoute, headers, body, "application/json");
    if (!res) {
        *error = "memory unreachable: " + httplib::to_string(res.error());
        return false;
    }
    // A refused credential (401) is dropped and the call made ONCE more with a
    // fresh one (the reference's withRenewedCATOnce, D123456789): the cache
    // keeps a token for hours, so without this a refused token is reused on
    // every retry. A 403 is the reader's access; a new token changes nothing.
    if (res->status == 401) {
        web_auth_.invalidate();
        std::string again_error;
        const auto fresh = web_auth_.get(&again_error);
        if (!fresh.empty() && fresh.value != token.value) {
            headers = {{"Cookie", cfg.auth_cookie + "=" + fresh.value},
                       {"Accept", "application/json"}};
            add_app_id_header(headers, cfg);
            res = client.Post(memory::kRoute, headers, body, "application/json");
            if (!res) {
                *error = "memory unreachable: " + httplib::to_string(res.error());
                return false;
            }
        }
    }
    if (res->status == 401 || res->status == 403) web_auth_.invalidate();
    if (res->status != 200) {
        *error = "memory HTTP " + std::to_string(res->status);
        return false;
    }
    const bool ok = field == nullptr ? memory::unwrap_data(res->body, out, error)
                                     : memory::unwrap(res->body, field, out, error);
    if (ok) *out = wire_names::inbound(std::move(*out), vocabulary(cfg));
    return ok;
}

Result<nlohmann::json> JournalClient::graphql(const std::string& body) {
    nlohmann::json data;
    std::string error;
    if (!memory_post(body, nullptr, &data, &error)) return Result<nlohmann::json>::failure(error);
    return Result<nlohmann::json>::success(std::move(data));
}

Result<nlohmann::json> JournalClient::graphql_field(const std::string& body, const char* field) {
    nlohmann::json v;
    std::string error;
    if (!memory_post(body, field, &v, &error)) return Result<nlohmann::json>::failure(error);
    return Result<nlohmann::json>::success(std::move(v));
}

// A person's photo: a day-fresh copy on disk, else the graph's signed URL
// (used once), fetched without a credential from an public HTTPS host through
// the same proxy, capped at 2 MB, written atomically. The decode is the
// texture cache's, from the file.
Result<std::string> JournalClient::fetch_person_photo(const std::string& person_id, const std::string& cacheDir) {
    using R = Result<std::string>;
    namespace sm = space_manage;
    if (!spaces::valid_id(person_id)) return R::failure("not a person id");
    const std::string& dir = cacheDir;
    if (dir.empty()) return R::failure("no cache directory");
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(dir) / "people", ec);
    const std::filesystem::path file = std::filesystem::path(dir) / "people" / (person_id + ".jpg");
    if (const auto t = std::filesystem::last_write_time(file, ec); !ec) {
        const auto age = std::filesystem::file_time_type::clock::now() - t;
        if (age >= std::chrono::seconds(0) && age < std::chrono::hours(24)) return R::success(file.string());
    }
    auto person = graphql_field(sm::photo_body(person_id), "person");
    if (!person.ok) return R::failure(person.error);
    const std::string uri = sm::parse_photo_uri(person.value);
    if (uri.empty()) return R::failure("no picture");
    std::string host, path;
    if (!sm::photo_url_ok(uri, &host, &path)) return R::failure("the picture's address is not one this client fetches");
#ifdef HANABI_ENABLE_TLS
    const auto& cfg = web_auth_.config();
    httplib::SSLClient client(host.c_str(), 443);
    hanabi::net::no_sigpipe(client);
    if (!cfg.proxy_host.empty() && cfg.proxy_port > 0) client.set_proxy(cfg.proxy_host.c_str(), cfg.proxy_port);
    client.set_follow_location(true);  // the signed URL 302s to the origin cache
    client.set_connection_timeout(5, 0);
    client.set_read_timeout(15, 0);
    constexpr std::size_t kCap = 2u << 20;
    std::string body;
    bool tooLarge = false;
    auto res = client.Get(path.c_str(), httplib::Headers{},
                          [&](const char* data, std::size_t n) {
                              if (body.size() + n > kCap) {
                                  tooLarge = true;
                                  return false;
                              }
                              body.append(data, n);
                              return true;
                          });
    if (tooLarge) return R::failure("the picture is larger than 2 MB");
    if (!res) return R::failure("the picture did not arrive: " + httplib::to_string(res.error()));
    if (res->status != 200 || body.empty()) return R::failure("the picture answered HTTP " + std::to_string(res->status));
    const std::filesystem::path tmp = file.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary);
        out.write(body.data(), static_cast<std::streamsize>(body.size()));
        if (!out) return R::failure("could not write the picture");
    }
    std::filesystem::rename(tmp, file, ec);
    if (ec) return R::failure("could not keep the picture");
    return R::success(file.string());
#else
    return R::failure("this build has no TLS");
#endif
}

Result<std::optional<link_preview::Card>> JournalClient::fetch_link_preview(
    const link_preview::Ref& r, int* ttl) {
    using R = Result<std::optional<link_preview::Card>>;
    namespace lp = link_preview;
    if (r.kind == lp::Kind::Issue) {
        // The issues CLI, as the reader (issue_runner.h; an E2E build never
        // spawns it). Where the id lives, then what it says.
        const auto place = issues::run(lp::issue_locate_args(r));
        if (!place.spawned) return R::failure(place.spawnError);
        if (place.exitCode != 0) return R::success(std::nullopt);
        const std::string ns = lp::issue_namespace(place.out);
        if (ns.empty()) return R::success(std::nullopt);
        const auto issue = issues::run(lp::issue_get_args(r, ns));
        if (!issue.spawned) return R::failure(issue.spawnError);
        if (issue.exitCode != 0) return R::success(std::nullopt);
        if (ttl) *ttl = lp::kIssueTtl;
        return R::success(lp::decode_issue(place.out, issue.out, r));
    }
    nlohmann::json v;
    std::string error;
    std::string body = lp::request_body(r);
    // A preview service that asks for an address instead of a kind and id
    // gets one from the endpoint's template, where {id} is the reference.
    if (const auto it = web_auth_.config().link_preview_urls.find(lp::kind_name(r.kind));
        it != web_auth_.config().link_preview_urls.end()) {
        std::string url = it->second;
        const std::string number = r.id.size()>1 ? r.id.substr(1) : r.id;
        for (const auto& [mark,value] : {std::pair{"{id}",r.id},std::pair{"{number}",number}})
          for (size_t p = url.find(mark); p != std::string::npos; p = url.find(mark, p))
            url.replace(p, std::string(mark).size(), value);
        json root = json::parse(body);
        root["variables"] = json{{"params", json{{"url", url}}.dump()}}.dump();
        body = root.dump();
    }
    if (!memory_post(body, "link_preview", &v, &error))
        return R::failure(error);
    if (ttl) *ttl = lp::ttl_seconds(v, lp::kFallbackTtl);
    return R::success(lp::decode(v, r));
}

Result<std::vector<spaces::Space>> JournalClient::list_spaces() {
    nlohmann::json v;
    std::string error;
    if (!memory_post(spaces::body(), "viewer", &v, &error))
        return Result<std::vector<spaces::Space>>::failure(error);
    auto list = spaces::parse(nlohmann::json{{"viewer", v}});
    if (!list) return Result<std::vector<spaces::Space>>::failure("the Spaces list was unreadable");
    return Result<std::vector<spaces::Space>>::success(std::move(*list));
}

Result<memory::Listing> JournalClient::memory_list(const std::string& path) {
    if (!memory::valid_path(path))
        return Result<memory::Listing>::failure("That folder name is not one memory accepts.");
    nlohmann::json v;
    std::string error;
    if (!memory_post(memory::list_body(path), "memory_namespace", &v, &error))
        return Result<memory::Listing>::failure(error);
    auto listing = memory::parse_listing(v, path);
    if (!listing) return Result<memory::Listing>::failure("the memory listing was unreadable");
    return Result<memory::Listing>::success(std::move(*listing));
}

Result<memory::Document> JournalClient::memory_read(const std::string& path,
                                                       const std::string& key) {
    if (!memory::valid_path(path) || !memory::valid_key(key))
        return Result<memory::Document>::failure("That file name is not one memory accepts.");
    nlohmann::json v;
    std::string error;
    if (!memory_post(memory::read_body(path, key), "memory", &v, &error))
        return Result<memory::Document>::failure(error);
    auto doc = memory::parse_document(v, path, key);
    if (!doc) return Result<memory::Document>::failure("the memory file was unreadable");
    return Result<memory::Document>::success(std::move(*doc));
}

Result<memory::Document> JournalClient::memory_write(const std::string& path,
                                                        const std::string& key,
                                                        const std::string& content,
                                                        const std::string& version) {
    if (!memory::valid_path(path) || !memory::valid_key(key))
        return Result<memory::Document>::failure("That file name is not one memory accepts.");
    if (content.size() > memory::kMaxBytes)
        return Result<memory::Document>::failure(
            "Memory files must be UTF-8 text no larger than 256 KiB.");
    nlohmann::json v;
    std::string error;
    if (!memory_post(memory::write_body(path, key, content, version), "memory_write", &v,
                     &error))
        return Result<memory::Document>::failure(error);
    auto doc = memory::parse_document(v, path, key);
    if (!doc || doc->content != content)
        return Result<memory::Document>::failure("the saved memory file did not come back as sent");
    return Result<memory::Document>::success(std::move(*doc));
}

JournalClient::~JournalClient() = default;

std::string JournalClient::backend_label() const { return "journal"; }

std::string JournalClient::round_trip(const std::string& payload_json,
                                         const std::string& expect_type,
                                         std::string* error, int timeout_secs) {
    const auto fail = [&](const std::string& why) {
        if (error != nullptr) *error = why;
        return std::string();
    };

    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);

    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);

    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return fail("could not parse " + url);
    struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};

    // The credential travels IN the command, not as a header: control commands
    // (list/create/attach) must each carry it.
    json cmd = json::parse(payload_json);
    cmd["auth"] = credential_auth(cfg, token.value);
    const json envelope = {{"sub", 0}, {"payload", cmd}};
    const std::string wire = envelope.dump();

    if (!send_wire(conn, q, wire))
        return fail("socket closed before the command was sent");

    const json msg = q.wait_for_type(expect_type, timeout_secs);
    if (msg.is_discarded()) {
        if (q.is_closed()) {
            auth_.invalidate();
            return fail("connection closed: " + q.why_closed());
        }
        return fail("timed out after " + std::to_string(timeout_secs) +
                    "s waiting for '" + expect_type + "'");
    }

    const std::string type = str_or(msg, "type", "");
    if (type == "error") {
        // A token the server rejects may be one our clock still believes in;
        // drop it so the next call mints fresh rather than retrying the same
        // rejected credential.
        auth_.invalidate();
        return fail("server error: " + str_or(msg, "message", "(no message)"));
    }
    if (type != expect_type)
        return fail("expected '" + expect_type + "', got '" + type + "'");

    return msg.dump();
}

namespace journal {

SessionSummary summary_from_wire_row(const nlohmann::json& row) {
    return summary_from_row(row);
}

std::vector<SessionSummary> parse_sessions_reply(const std::string& msg_json) {
    json msg = json::parse(msg_json, nullptr, false);
    if (msg.is_discarded() || !msg.contains("sessions") ||
        !msg["sessions"].is_array())
        return {};

    std::vector<json> rows(msg["sessions"].begin(), msg["sessions"].end());
    std::stable_sort(rows.begin(), rows.end(), by_last_seq_desc);

    // --- children fold into their parent's count, and leave the list ------
    // Every session the server knows is its own row here, spawned sub-agents
    // included, each carrying the id of the thread that spawned it in
    // `parent` (the journal backend's durable parent link, spec 024, projected into
    // the catalog by spec 036 DEC-9 precisely so "a client can badge or group
    // children"). Rendered as-is that puts every sub-agent in the sidebar as
    // a peer of the thread that owns it — which is noise, and not what the
    // reference client does with them.
    //
    // So one pass tallies each child onto its parent, and the child rows are
    // then dropped. Two passes over the reply, no per-row lookup: this runs
    // on a catalog of a couple of thousand rows every poll.
    struct ChildTally {
        int total = 0;
        int running = 0;
    };
    std::unordered_map<std::string, ChildTally> tally;
    for (const json& s : rows) {
        const std::string parent = str_or(s, "parent", "");
        if (parent.empty()) continue;
        // The child's own state, read exactly as a top-level row's would be,
        // so "running" means the same thing in the count as in the glyph.
        SessionSummary child;
        apply_state(s, child);
        ChildTally& t = tally[parent];
        ++t.total;
        if (child.state == ThreadState::Running) ++t.running;
    }

    std::vector<SessionSummary> out;
    out.reserve(rows.size());
    for (const json& s : rows) {
        // A child is counted, not listed. Note this drops a child whose
        // parent is not in this reply too: it is still a sub-agent, and the
        // sidebar showing it as a root thread was the thing being fixed.
        if (!str_or(s, "parent", "").empty()) continue;
        SessionSummary sum = summary_from_row(s);
        if (sum.id.empty()) continue;
        if (auto it = tally.find(sum.id); it != tally.end()) {
            sum.sub_agent_count = it->second.total;
            sum.sub_agent_running_count = it->second.running;
        }
        out.push_back(std::move(sum));
    }
    return out;
}

std::vector<SessionSummary> parse_subagents_reply(const std::string& msg_json,
                                                  std::size_t limit) {
    json msg = json::parse(msg_json, nullptr, false);
    if (msg.is_discarded() || !msg.contains("sessions") ||
        !msg["sessions"].is_array() || limit == 0)
        return {};
    std::vector<json> rows(msg["sessions"].begin(), msg["sessions"].end());
    std::stable_sort(rows.begin(), rows.end(), by_last_seq_desc);
    std::vector<SessionSummary> out;
    out.reserve(std::min(limit, rows.size()));
    for (const json& row : rows) {
        if (str_or(row, "parent", "").empty()) continue;
        SessionSummary child = summary_from_row(row);
        if (child.id.empty()) continue;
        out.push_back(std::move(child));
        if (out.size() == limit) break;
    }
    return out;
}

std::string fork_command_json(const std::string& source_session_id) {
    return json{{"cmd", "fork"}, {"source_session_id", source_session_id}}
        .dump();
}

std::string fork_with_prompt_command_json(const std::string& source_session_id,
                                          const std::string& prompt,
                                          const std::string& title) {
    return json{{"cmd", "fork_with_prompt"},
                {"source_session_id", source_session_id},
                {"prompt", prompt},
                {"title", title}}
        .dump();
}

Result<std::string> message_request_json(const OutgoingMessage& message,
                                         const std::string& apply) {
    const auto valid = attachments::validate_message(message);
    if (!valid.ok) return Result<std::string>::failure(valid.error);
    json files = json::array();
    // A FILE THAT CAN NO LONGER BE READ DOES NOT HOLD THE MESSAGE (the
    // reference's 0.8.9). Staged, then moved, deleted or emptied before the
    // send: the words still go, and the file goes as a line naming it and
    // where it was, so the agent -- and the reader, in the sent bubble -- can
    // see what was meant to be attached. Over the size cap is still a refusal:
    // that file is readable, and sending it would be wrong, not impossible.
    std::string mentions;
    for (const Attachment& attachment : message.attachments) {
        auto encoded = attachments::read_base64(attachment);
        if (!encoded.ok) {
            const bool unreadable =
                encoded.error.find("no longer available") != std::string::npos ||
                encoded.error.find("empty or unreadable") != std::string::npos;
            if (!unreadable) return Result<std::string>::failure(encoded.error);
            if (!mentions.empty()) mentions += "\n";
            mentions += "[" + attachment.name + " could not be read from " +
                        attachment.path + " when this was sent]";
            continue;
        }
        files.push_back({{"media_type", attachment.media_type},
                         {"name", attachment.name},
                         {"data", std::move(encoded.value)}});
    }
    std::string text = message.text;
    if (!mentions.empty()) text += (text.empty() ? "" : "\n\n") + mentions;
    const std::string body =
        json{{"messages", json::array({json{{"text", text},
                                             {"apply", apply},
                                             {"attachments", std::move(files)}}})}}
            .dump();
    if (body.size() > attachments::kMaxRequestBytes)
        return Result<std::string>::failure(
            "Those files are too large to send together. Remove one and try again.");
    return Result<std::string>::success(body);
}

Result<std::uint64_t> parse_message_response(const std::string& body) {
    const json response = json::parse(body, nullptr, false);
    if (response.is_discarded() || !response.contains("input_ids") ||
        !response["input_ids"].is_array() || response["input_ids"].size() != 1 ||
        !response["input_ids"][0].is_number_unsigned())
        return Result<std::uint64_t>::failure(
            "The server accepted the upload but returned no input id.");
    const std::uint64_t id = response["input_ids"][0].get<std::uint64_t>();
    if (id == 0)
        return Result<std::uint64_t>::failure(
            "The server accepted the upload but returned no input id.");
    return Result<std::uint64_t>::success(id);
}

SendFailure message_http_failure(int status, const std::string& body,
                                 const std::string& code,
                                 const std::string& app_id_state) {
    const json response = json::parse(body, nullptr, false);
    std::string detail =
        app_id_refusal_message(code, app_id_state, "sending files");
    if (detail.empty() && !response.is_discarded()) {
        detail = str_or(response, "message", "");
        if (detail.empty()) detail = str_or(response, "error", "");
        if (detail.empty() && response.contains("error") &&
            response["error"].is_object()) {
            detail = str_or(response["error"], "message", "");
            if (detail.empty()) detail = str_or(response["error"], "detail", "");
        }
    }
    if (detail.empty()) detail = "HTTP " + std::to_string(status);
    SendFailureKind kind = SendFailureKind::Unknown;
    if (status == 400 || status == 401 || status == 403 || status == 404 ||
        status == 409 || status == 410 || status == 413 || status == 415 || status == 422 ||
        status == 431)
        kind = SendFailureKind::Rejected;
    return SendFailure{kind, detail};
}

std::string parse_created_session_id(const std::string& msg_json) {
    const json msg = json::parse(msg_json, nullptr, false);
    if (msg.is_discarded()) return {};
    return str_or(obj_at(msg, "session"), "session_id", "");
}

bool hello_has_capability(const std::string& hello_json,
                          const std::string& capability) {
    const json hello = json::parse(hello_json, nullptr, false);
    return !hello.is_discarded() && wire::capabilities_from(hello).has(capability);
}

// The capabilities a session already holds, for the parsers an attach calls
// after it has parsed the hello once. A direct caller with no attach behind
// it still gets an answer from the greeting it handed over.
static wire::Capabilities capabilities_of(const json& hello, const Session& out) {
    if (!out.capabilities_advertised) return wire::capabilities_from(hello);
    wire::Capabilities caps;
    caps.advertised = true;
    caps.tokens.insert(out.capabilities.begin(), out.capabilities.end());
    return caps;
}

ContextUsage parse_context_usage(const std::string& hello_json) {
    const json hello = json::parse(hello_json, nullptr, false);
    if (hello.is_discarded()) return {};
    return context_usage_from_state(obj_at(hello, "state"));
}

void parse_session_brakes(const std::string& hello_json, Session& out) {
    const json hello = json::parse(hello_json, nullptr, false);
    if (hello.is_discarded()) return;
    apply_brakes_from_state(obj_at(hello, "state"), out);
}

}  // namespace journal

// --- The catalog: one walk, held -------------------------------------------
//
// `list_sessions` and `list_subagents` are two readings of one decoded
// catalog, not two asks. A read walks `fleet` a page at a time -- the head
// of it when a recent whole walk vouches for the rest, the whole of it
// when none does -- and decodes only the rows whose fingerprint moved.
// When `fleet` does not answer, the paged `list` fallback runs on a fresh
// socket, because a server still writing a timed-out reply would queue
// the fallback behind it; the whole-set list ask is never sent again,
// since the server refuses it past its own cap and a page cursor reaches
// the same rows inside stated bounds.

Result<fleet::Walk> JournalClient::walk_control(
    const char* cmd, const char* expect, const fleet::HeldLookup& held,
    bool by_recency,
    const std::function<void(std::vector<json>, std::optional<std::int64_t>)>& sink) {
    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return Result<fleet::Walk>::failure(auth_err);
    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr)
        return Result<fleet::Walk>::failure("could not parse " + url);
    struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};
    const bool is_fleet = std::string(cmd) == "fleet";
    return fleet::walk_pages(
        [&](const std::optional<json>& cursor) -> Result<fleet::Page> {
            json payload = {{"cmd", cmd},
                            {"auth", credential_auth(cfg, token.value)},
                            {"page", fleet::page_ask(fleet::kPageLimit, cursor,
                                                     is_fleet)}};
            if (!send_envelope(conn, q, 0, std::move(payload)))
                return Result<fleet::Page>::failure(
                    "socket closed before the catalog ask was sent");
            json msg = q.wait_for_type(expect, fleet::kReplyTimeoutSecs);
            if (msg.is_discarded()) {
                if (q.is_closed()) {
                    auth_.invalidate();
                    return Result<fleet::Page>::failure("connection closed: " +
                                                         q.why_closed());
                }
                return Result<fleet::Page>::failure(
                    "timed out after " +
                    std::to_string(fleet::kReplyTimeoutSecs) +
                    "s waiting for '" + expect + "'");
            }
            if (str_or(msg, "type", "") == "error") {
                auth_.invalidate();
                return Result<fleet::Page>::failure(
                    "server error: " + str_or(msg, "message", "(no message)"));
            }
            auto page = fleet::page_from_reply(std::move(msg));
            if (!page)
                return Result<fleet::Page>::failure(
                    "catalog reply carried no sessions page");
            if (std::getenv("HANABI_DUMP"))
                std::fprintf(stderr, "[catalog] %s page rows=%zu total=%lld cursor=%d\n",
                             cmd, page->sessions.size(),
                             page->total ? static_cast<long long>(*page->total) : -1LL,
                             page->cursor ? 1 : 0);
            return Result<fleet::Page>::success(std::move(*page));
        },
        sink, held, by_recency);
}

namespace {

ColdCatalog::Entry catalog_entry(const SessionSummary& s, fleet::HeldMark mark,
                                 std::uint64_t written = 0) {
    ColdCatalog::Entry e;
    e.row = s;
    e.mark.digest = mark.digest.hash;
    e.mark.leaves = static_cast<std::uint32_t>(mark.digest.leaves);
    e.mark.recency = mark.recency;
    e.mark.written = static_cast<std::uint32_t>(written);
    return e;
}

fleet::HeldMark held_mark(const ColdMark& m) {
    return {{m.digest, m.leaves}, m.recency};
}

template<typename Catalog>
void tally_row(Catalog& c, const SessionSummary& s, int delta) {
    if (s.parent_id.empty()) return;
    auto& t = c.child_tally[s.parent_id];
    t.first += delta;
    if (s.state == ThreadState::Running) t.second += delta;
    if (t.first <= 0) c.child_tally.erase(s.parent_id);
}

// Changed rows first, in the order they arrived; the rest keep theirs.
template<typename Catalog>
void move_to_front(Catalog& c, const std::vector<std::string>& ids) {
    if (ids.empty()) return;
    std::unordered_set<std::string_view> placed;
    std::vector<std::string> next;
    next.reserve(ids.size() + c.front.size());
    for (const std::string& id : ids)
        if (placed.insert(id).second && c.rows.contains(id)) next.push_back(id);
    for (const std::string& id : c.front)
        if (placed.insert(id).second && c.rows.contains(id)) next.push_back(id);
    c.front = std::move(next);
}

// Every row in catalog order: what moved, then the file. The visitor
// says false to stop.
template<typename Catalog, typename Fn>
void each_in_order(const Catalog& c, Fn&& fn,
                   std::optional<bool> child = std::nullopt) {
    std::unordered_set<std::string_view> front;
    front.reserve(c.front.size());
    for (const std::string& id : c.front) {
        front.insert(id);
        if (const auto e = c.rows.find_entry(id))
            if ((!child || e->mark.child == *child) && !fn(*e)) return;
    }
    bool going = true;
    c.rows.scan_base(
        [&](const ColdCatalog::Entry& e) {
            if (going && front.count(e.row.id) == 0) going = fn(e);
        },
        [&](const ColdMark& m) { return !child || m.child == *child; });
    if (!going) return;
    // Overlay rows nothing moved to the front -- a refused row the file
    // wouldn't take -- still belong to the catalog.
    c.rows.scan_overlay([&](const ColdCatalog::Entry& e) {
        if (going && front.count(e.row.id) == 0 &&
            (!child || e.mark.child == *child))
            going = fn(e);
    });
}

}  // namespace

SessionSummary JournalClient::catalog_summary(const Catalog& c,
                                              const ColdCatalog::Entry& row) {
    SessionSummary out = row.row;
    if (auto it = c.child_tally.find(out.id); it != c.child_tally.end()) {
        out.sub_agent_count = it->second.first;
        out.sub_agent_running_count = it->second.second;
    }
    return out;
}

void JournalClient::rebuild_child_tally(Catalog& c) {
    c.child_tally.clear();
    c.rows.scan_rows([&](const SessionSummary& s) { tally_row(c, s, 1); });
}

Result<bool> JournalClient::refresh_catalog() {
    std::lock_guard<std::mutex> read_lock(catalog_read_mu_);
    Catalog& c = *catalog_;
    const double now = steady_secs();
    // A snapshot, not a copy of the catalog: the mapped file is shared
    // and only the small overlay travels. Pushes that land during the
    // walk fold into the live catalog and win at the merge below.
    ColdCatalog held;
    bool by_recency = false;
    bool head_vouched = false;
    bool asks_fleet = true;
    std::uint64_t started_at = 0;
    {
        std::lock_guard<std::mutex> lock(c.mu);
        started_at = c.revision;
        asks_fleet = c.breaker.asks(now);
        by_recency = c.feed_live || !c.presence.is_present();
        head_vouched =
            c.has_read && c.whole_at &&
            fleet::whole_walk_vouches(now - *c.whole_at,
                                      c.presence.seconds(now) - c.whole_presence,
                                      c.feed_live);
        held = c.rows;
    }
    const fleet::HeldLookup marks =
        [&held](std::string_view id) -> std::optional<fleet::HeldMark> {
        const auto m = held.mark_of(id);
        return m ? std::optional(held_mark(*m)) : std::nullopt;
    };
    // Decode outside the lock, a page at a time, and only what moved. An
    // unchanged row keeps the copy already held, which is most of a
    // catalog on most polls. The page's JSON dies in this sink; see
    // fleet_catalog.h for what holding it all cost live.
    std::vector<std::string> read;
    std::unordered_map<std::string, ColdCatalog::Entry> decoded_rows;
    std::size_t decoded = 0;
    const auto decode_page = [&](std::vector<json> rows,
                                 std::optional<std::int64_t> total) {
        if (read.empty() && total && *total > 0) {
            read.reserve(static_cast<std::size_t>(*total));
            decoded_rows.reserve(static_cast<std::size_t>(*total));
        }
        for (const json& wire : rows) {
            const std::string id = fleet::row_id(wire);
            if (id.empty()) continue;
            const fleet::RowDigest digest = fleet::row_digest(wire);
            if (const auto m = held.mark_of(id);
                m && m->digest == digest.hash && m->leaves == digest.leaves) {
                read.push_back(id);
                continue;
            }
            SessionSummary summary = summary_from_row(wire);
            if (summary.id.empty()) continue;
            ++decoded;
            read.push_back(id);
            decoded_rows.emplace(
                id,
                catalog_entry(
                    summary, fleet::HeldMark{digest, fleet::recency_ms(wire)}));
        }
    };
    std::optional<fleet::Walk> walk;
    fleet::Coverage coverage = fleet::Coverage::Partial;
    bool fallback = false;
    std::string fleet_error;
    if (asks_fleet) {
        auto got = walk_control("fleet", "fleet",
                                head_vouched ? marks : fleet::HeldLookup{}, by_recency,
                                decode_page);
        if (got.ok) {
            walk = std::move(got.value);
            coverage = walk->coverage();
            std::lock_guard<std::mutex> lock(c.mu);
            c.breaker.note_answered();
        } else {
            fleet_error = got.error;
            if (fleet::no_reply(got.error)) {
                std::lock_guard<std::mutex> lock(c.mu);
                c.breaker.note_no_reply(now);
            }
        }
    }
    if (!walk) {
        fallback = true;
        // `list` may answer short and says nothing about completeness, so
        // its read stays partial however cleanly the cursor closed.
        read.clear();  // a failed fleet walk's pages prove nothing
        decoded_rows.clear();
        decoded = 0;
        auto got = walk_control("list", "sessions", {}, false, decode_page);
        if (!got.ok)
            return Result<bool>::failure(fleet_error.empty() ? got.error
                                                             : fleet_error +
                                                                   "; list fallback: " +
                                                                   got.error);
        walk = std::move(got.value);
        coverage = fleet::Coverage::Partial;
    }
    const std::size_t pages = walk->pages;
    const std::size_t wire_rows = walk->received;
    if (std::getenv("HANABI_DUMP"))
        std::fprintf(stderr,
                     "[catalog] walk pages=%zu rows=%zu duplicates=%zu decoded=%zu held_before=%zu fallback=%d\n",
                     pages, wire_rows, walk->duplicates, decoded, held.size(),
                     fallback ? 1 : 0);

    std::lock_guard<std::mutex> lock(c.mu);
    ++c.revision;
    const std::uint64_t revision = c.revision;
    std::unordered_set<std::string_view> read_ids;
    read_ids.reserve(read.size());
    for (const std::string& id : read) read_ids.insert(id);
    // A push that landed while this walk ran is newer than the page that
    // named its row, so the held copy -- or its removal -- wins. Rows the
    // walk never saw but a push did go first: they just moved.
    std::vector<ColdCatalog::Entry> pushed;
    const auto note_pushed = [&](const ColdCatalog::Entry& e) {
        if (e.mark.written > started_at && read_ids.count(e.row.id) == 0)
            pushed.push_back(e);
    };
    if (c.base_revision > started_at)
        c.rows.scan(note_pushed);
    else
        c.rows.scan_overlay(note_pushed);
    const bool head = coverage != fleet::Coverage::Whole;
    if (!head) {
        // Only a whole walk may replace the held set, and it rewrites
        // the file in walk order: pushes first, then what it read.
        std::vector<ColdCatalog::Entry> entries;
        entries.reserve(pushed.size() + read.size());
        std::unordered_set<std::string> placed;
        for (auto& e : pushed)
            if (placed.insert(e.row.id).second) entries.push_back(std::move(e));
        for (const std::string& id : read) {
            if (auto gone = c.removed_at.find(id);
                gone != c.removed_at.end() && gone->second > started_at)
                continue;
            if (!placed.insert(id).second) continue;
            if (const auto live = c.rows.find_entry(id);
                live && live->mark.written > started_at) {
                entries.push_back(*live);
            } else if (auto fresh = decoded_rows.find(id);
                       fresh != decoded_rows.end()) {
                fresh->second.mark.written =
                    static_cast<std::uint32_t>(revision);
                entries.push_back(std::move(fresh->second));
            } else if (const auto was = held.find_entry(id)) {
                entries.push_back(*was);
            }
        }
        c.rows.replace(std::move(entries));
        c.front.clear();
        c.base_revision = revision;
        rebuild_child_tally(c);
    } else {
        // A partial read doesn't prove an omitted row left. Decoded rows
        // land in the overlay and the read order becomes the front.
        std::vector<std::string> order;
        order.reserve(read.size() + pushed.size());
        for (const auto& e : pushed) order.push_back(e.row.id);
        for (const std::string& id : read) {
            if (auto gone = c.removed_at.find(id);
                gone != c.removed_at.end() && gone->second > started_at) {
                if (const auto was = c.rows.find(id)) tally_row(c, *was, -1);
                c.rows.erase(id);
                continue;
            }
            const auto live = c.rows.find_entry(id);
            if (live && live->mark.written > started_at) {
                order.push_back(id);
                continue;
            }
            if (auto fresh = decoded_rows.find(id);
                fresh != decoded_rows.end()) {
                if (live) tally_row(c, live->row, -1);
                fresh->second.mark.written =
                    static_cast<std::uint32_t>(revision);
                tally_row(c, fresh->second.row, 1);
                c.rows.upsert(std::move(fresh->second));
            }
            if (c.rows.contains(id)) order.push_back(id);
        }
        move_to_front(c, order);
    }
    c.has_read = true;
    c.last_read = now;
    if (coverage == fleet::Coverage::Whole) {
        c.whole_at = now;
        c.whole_presence = c.presence.seconds(now);
        // Removals older than a whole walk have nothing left to guard.
        std::erase_if(c.removed_at, [&](const auto& e) {
            return e.second <= started_at;
        });
    }
    c.cost = CatalogCost{pages, wire_rows, decoded, c.rows.size(), coverage,
                         fallback};
    return Result<bool>::success(true);
}

JournalClient::CatalogCost JournalClient::catalog_cost() const {
    std::lock_guard<std::mutex> lock(catalog_->mu);
    return catalog_->cost;
}

void JournalClient::note_app_active(bool active) {
    std::lock_guard<std::mutex> lock(catalog_->mu);
    catalog_->presence.note(active, steady_secs());
}

CatalogUpdate JournalClient::fold_catalog_delta(Catalog& c,
                                                   fleet::DeltaBatch batch,
                                                   bool snapshot) {
    // Decode before the lock; the lock is for the fold, not the JSON.
    struct Decoded {
        SessionSummary summary;
        fleet::HeldMark mark;
        bool carried_tree = false;
    };
    std::vector<Decoded> decoded;
    decoded.reserve(batch.upserts.size());
    for (const json& wire : batch.upserts) {
        SessionSummary summary = summary_from_row(wire);
        if (summary.id.empty()) continue;
        decoded.push_back({std::move(summary),
                           fleet::HeldMark{fleet::row_digest(wire),
                                           fleet::recency_ms(wire)},
                           wire.contains("tree")});
    }
    std::lock_guard<std::mutex> lock(c.mu);
    ++c.revision;
    const std::uint64_t revision = c.revision;
    CatalogUpdate out;
    out.snapshot = snapshot;
    if (snapshot) {
        c.removed_at.clear();
        c.front.clear();
        std::vector<ColdCatalog::Entry> entries;
        std::unordered_set<std::string> seen;
        for (auto& row : decoded)
            if (seen.insert(row.summary.id).second)
                entries.push_back(
                    catalog_entry(row.summary, row.mark, revision));
        c.rows.replace(std::move(entries));
        c.base_revision = revision;
        rebuild_child_tally(c);
        c.has_read = true;
        c.last_read = steady_secs();
        c.whole_at = c.last_read;
        c.whole_presence = c.presence.seconds(c.last_read);
        each_in_order(c, [&](const ColdCatalog::Entry& e) {
            (e.row.parent_id.empty() ? out.roots : out.children)
                .push_back(catalog_summary(c, e));
            return true;
        });
        return out;
    }
    std::vector<std::string> affected_roots;
    const auto note_root = [&](const std::string& id) {
        if (!id.empty() &&
            std::find(affected_roots.begin(), affected_roots.end(), id) ==
                affected_roots.end())
            affected_roots.push_back(id);
    };
    std::vector<std::string> changed;
    // A delta names a handful of rows. The tally moves by those rows and
    // the overlay takes them; the file behind it doesn't move at all.
    for (const std::string& id : batch.removed) {
        if (const auto was = c.rows.find(id)) {
            note_root(was->parent_id);
            tally_row(c, *was, -1);
            c.rows.erase(id);
        }
        c.removed_at[id] = revision;
        out.removed.push_back(id);
    }
    for (auto& row : decoded) {
        if (const auto was = c.rows.find(row.summary.id)) {
            note_root(was->parent_id);
            tally_row(c, *was, -1);
            // The push omitted the tree, so the held copy stands.
            if (!row.carried_tree) {
                row.summary.working_descendants = was->working_descendants;
                row.summary.parked_descendants = was->parked_descendants;
                row.summary.parked_wait = was->parked_wait;
                row.summary.parked_since_unix_ms = was->parked_since_unix_ms;
            }
        }
        changed.push_back(row.summary.id);
        if (row.summary.parent_id.empty())
            note_root(row.summary.id);
        else
            note_root(row.summary.parent_id);
        tally_row(c, row.summary, 1);
        c.rows.upsert(catalog_entry(row.summary, row.mark, revision));
        c.removed_at.erase(changed.back());
    }
    move_to_front(c, changed);
    for (const std::string& id : changed)
        if (const auto e = c.rows.find_entry(id);
            e && !e->row.parent_id.empty())
            out.children.push_back(catalog_summary(c, *e));
    for (const std::string& id : affected_roots)
        if (const auto e = c.rows.find_entry(id); e && e->row.parent_id.empty())
            out.roots.push_back(catalog_summary(c, *e));
    return out;
}


Result<std::vector<SessionSummary>> JournalClient::list_sessions() {
    auto refreshed = refresh_catalog();
    if (!refreshed.ok)
        return Result<std::vector<SessionSummary>>::failure(refreshed.error);
    std::lock_guard<std::mutex> lock(catalog_->mu);
    std::vector<SessionSummary> out;
    out.reserve(catalog_->rows.size() / 2 + 1024);
    each_in_order(
        *catalog_,
        [&](const ColdCatalog::Entry& e) {
            out.push_back(catalog_summary(*catalog_, e));
            return true;
        },
        false);
    if (out.empty())
        return Result<std::vector<SessionSummary>>::failure(
            "catalog walk had no readable sessions");
    return Result<std::vector<SessionSummary>>::success(std::move(out));
}

Result<std::vector<SessionSummary>> JournalClient::list_subagents(
    std::size_t limit) {
    // The children arrived with the roots. A fresh catalog answers this
    // with no wire at all; a stale one takes the same paged walk the roots
    // would, never a second whole ask of its own.
    bool fresh = false;
    {
        std::lock_guard<std::mutex> lock(catalog_->mu);
        fresh = catalog_->has_read &&
                steady_secs() - catalog_->last_read < fleet::kPollSecs;
    }
    if (!fresh) {
        auto refreshed = refresh_catalog();
        if (!refreshed.ok)
            return Result<std::vector<SessionSummary>>::failure(refreshed.error);
    }
    std::lock_guard<std::mutex> lock(catalog_->mu);
    std::vector<SessionSummary> out;
    out.reserve(std::min(limit, catalog_->rows.size()));
    each_in_order(
        *catalog_,
        [&](const ColdCatalog::Entry& e) {
            out.push_back(catalog_summary(*catalog_, e));
            return out.size() < limit;
        },
        true);
    return Result<std::vector<SessionSummary>>::success(std::move(out));
}

// --- Held sockets ----------------------------------------------------------
//
// One per admitted open session, and one for the catalog. Both run on their
// own thread with their own credential cache, because a subscription may be
// stopped from a detached thread while the client that made it is already
// gone. Stopping is a flag every wait polls, never a close from another
// thread: the worker owns its socket, so there is no second handshake to
// refuse and no dropped socket nobody released.

namespace {

struct ThreadSubscription : EventSubscription {
    std::shared_ptr<std::atomic<bool>> stopped =
        std::make_shared<std::atomic<bool>>(false);
    std::thread worker;
    std::mutex stop_mu;
    void stop() override {
        stopped->store(true);
        std::lock_guard<std::mutex> lock(stop_mu);
        if (worker.joinable() && worker.get_id() != std::this_thread::get_id())
            worker.join();
    }
    ~ThreadSubscription() override { stop(); }
};

bool sleep_unless_stopped(double secs, const std::atomic<bool>& stopped) {
    const auto until = std::chrono::steady_clock::now() +
                       std::chrono::duration<double>(secs);
    while (!stopped.load() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return !stopped.load();
}

// The next message, waking often enough that a stop is prompt. A discarded
// json means "nothing yet"; the queue itself says whether it closed.
json next_message(FrameQueue& q) {
    return q.wait_for_next(std::chrono::steady_clock::now() +
                           std::chrono::milliseconds(100));
}

std::mutex& pacer_mu() {
    static std::mutex mu;
    return mu;
}
live::RedialPacer& redial_pacer() {
    static live::RedialPacer pacer;
    return pacer;
}

}  // namespace

std::unique_ptr<EventSubscription> JournalClient::subscribe_events(
    const std::string& session_id, EventSink sink) {
    auto sub = std::make_unique<ThreadSubscription>();
    const auto stopped = sub->stopped;
    const journal::AuthConfig cfg = auth_.config();
    const journal::Token seed = auth_.cached();
    sub->worker = std::thread([cfg, seed, session_id, sink, stopped] {
        journal::TokenCache auth(cfg);  // minted here, never on the caller's thread
        if (!seed.empty()) auth.seed(seed);
        live::ReconnectGovernor governor;
        int attempt = 0;
        bool connected_once = false;
        while (!stopped->load()) {
            std::string code;
            std::string message;
            bool immediate = false;
            {
                std::string auth_err;
                const auto token = auth.get(&auth_err);
                const auto qOwned = std::make_shared<FrameQueue>();
                qOwned->backlog.limit = stream_budget::kHeldSocketBytes;
                FrameQueue& q = *qOwned;
                ws_conn* conn = token.empty()
                                    ? nullptr
                                    : open_chat_socket(cfg, ws_chat_url(cfg), qOwned);
                struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};
                bool attached = false;
                if (conn == nullptr) {
                    message = auth_err.empty() ? "could not dial the chat socket"
                                               : auth_err;
                } else if (!send_envelope(
                               conn, q, 1,
                               json{{"cmd", "attach"},
                                    {"session_id", session_id},
                                    {"auth", credential_auth(cfg, token.value)}})) {
                    message = "socket closed before attach was sent";
                } else {
                    // One reader for the connection's whole life: the hello,
                    // then the frames. Nothing else can dial this session
                    // beside it, because this loop is the session's socket.
                    const double hello_by = steady_secs() + kReplyTimeoutSecs;
                    while (!stopped->load()) {
                        if (!attached && steady_secs() > hello_by) {
                            message = "timed out waiting for 'hello'";
                            break;
                        }
                        const json msg = next_message(q);
                        if (msg.is_discarded()) {
                            if (!q.is_closed()) continue;
                            message = q.why_closed();
                            // A detach the envelope reader turned into a close
                            // keeps its reason in the words: "detached:
                            // host_draining" for the coded three arrives as
                            // an error first, and the rest are bare closes.
                            if (message.find("detached:") != std::string::npos)
                                code = message.substr(message.find(':') + 2);
                            break;
                        }
                        const std::string type = str_or(msg, "type", "");
                        if (type == "error") {
                            code = str_or(msg, "code", "");
                            message = str_or(msg, "message", "(no message)");
                            // A move the server asked for says nothing
                            // about the credential; dropping it would put
                            // a mint in front of every redeploy redial.
                            if (!live::planned_move_code(code)) auth.invalidate();
                            break;
                        }
                        if (type == "hello" && !attached) {
                            attached = true;
                            attempt = 0;
                            // A reconnect catches the pane up at once; the
                            // first hello does not, because the load that
                            // opened the tab is already fetching it.
                            if (connected_once) sink.emit_activity("reconnected");
                            connected_once = true;
                            continue;
                        }
                        if (type != "frame" || !attached) continue;
                        // Durable frames only. Ephemeral deltas are the
                        // tokens of a block still being written, and the
                        // catch-up reads durable rows, so waking it for
                        // tokens would page a transcript that has not
                        // gained a row yet.
                        if (str_or(msg, "frame", "") == "durable")
                            sink.emit_activity(
                                str_or(obj_at(msg, "event"), "type", "frame"));
                    }
                }
            }
            if (stopped->load()) return;
            if (live::terminal_refusal(code, message)) {
                sink.emit_refusal("attach refused: " + message);
                return;
            }
            const bool planned = live::planned_move_code(code);
            immediate = planned;
            const auto decision = governor.admit(
                planned ? live::ReconnectGovernor::Cause::PlannedMove
                        : live::ReconnectGovernor::Cause::Fault,
                immediate, attempt + 1, steady_secs());
            if (decision.charged) ++attempt;
            if (decision.give_up || attempt > live::kMaxAttempts) {
                sink.emit_error(decision.give_up
                                    ? decision.reason
                                    : "gave up after " +
                                          std::to_string(live::kMaxAttempts) +
                                          " attempts: " + message);
                return;
            }
            double delay = decision.wait_secs > 0
                               ? decision.wait_secs * jitter_between(0.7, 1.3)
                               : 0;
            if (delay == 0) {
                std::lock_guard<std::mutex> lock(pacer_mu());
                delay = redial_pacer().slot(steady_secs(), jitter_between(0, 1));
            }
            if (!sleep_unless_stopped(delay, *stopped)) return;
            // A closed tab is never redialled: the stop flag is the tab
            // closing, and it was just checked after the wait as well.
        }
    });
    return sub;
}

std::unique_ptr<EventSubscription> JournalClient::subscribe_catalog(
    CatalogSink sink) {
    auto sub = std::make_unique<ThreadSubscription>();
    const auto stopped = sub->stopped;
    const journal::AuthConfig cfg = auth_.config();
    const auto catalog = catalog_;
    const journal::Token seed = auth_.cached();
    sub->worker = std::thread([cfg, seed, sink, stopped, catalog] {
        journal::TokenCache auth(cfg);
        if (!seed.empty()) auth.seed(seed);
        const auto set_live = [&](bool on) {
            {
                std::lock_guard<std::mutex> lock(catalog->mu);
                if (catalog->feed_live == on) return;
                catalog->feed_live = on;
            }
            if (sink.on_live) sink.on_live(on);
        };
        int failures = 0;
        while (!stopped->load()) {
            bool subscribed = false;
            bool short_lived = false;
            bool budget_overflow = false;
            {
                bool asks = true;
                {
                    std::lock_guard<std::mutex> lock(catalog->mu);
                    asks = catalog->breaker.asks(steady_secs());
                }
                std::string auth_err;
                const auto token = asks ? auth.get(&auth_err)
                                        : journal::Token{};
                const auto qOwned = std::make_shared<FrameQueue>();
                qOwned->backlog.limit = stream_budget::kHeldSocketBytes;
                FrameQueue& q = *qOwned;
                ws_conn* conn = token.empty()
                                    ? nullptr
                                    : open_chat_socket(cfg, ws_chat_url(cfg), qOwned);
                struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};
                if (conn != nullptr &&
                    send_envelope(conn, q, 0,
                                  json{{"cmd", "fleet"},
                                       {"auth", credential_auth(cfg, token.value)},
                                       {"page", fleet::page_ask(
                                                    fleet::kFeedOpeningLimit,
                                                    std::nullopt, true)}})) {
                    fleet::DeltaCoalescer pending;
                    std::optional<double> flush_at;
                    double subscribed_at = 0;
                    const double reply_by = steady_secs() + fleet::kReplyTimeoutSecs;
                    const auto deliver = [&] {
                        flush_at.reset();
                        if (pending.empty()) return;
                        CatalogUpdate update = JournalClient::fold_catalog_delta(
                            *catalog, pending.take(), false);
                        if (sink.on_update) sink.on_update(std::move(update));
                    };
                    while (!stopped->load()) {
                        if (!subscribed && steady_secs() > reply_by) {
                            std::lock_guard<std::mutex> lock(catalog->mu);
                            catalog->breaker.note_no_reply(steady_secs());
                            break;
                        }
                        if (flush_at && steady_secs() >= *flush_at) deliver();
                        json msg = next_message(q);
                        if (msg.is_discarded()) {
                            if (q.is_closed()) break;
                            continue;
                        }
                        const std::string type = str_or(msg, "type", "");
                        if (type == "error") {
                            auth.invalidate();
                            if (!subscribed) break;
                            continue;  // a push-time error is not the feed dying
                        }
                        if (type == "fleet") {
                            auto page = fleet::page_from_reply(std::move(msg));
                            if (!page) continue;
                            if (std::getenv("HANABI_DUMP"))
                                std::fprintf(stderr, "[catalog] feed fleet rows=%zu total=%lld cursor=%d subscribed=%d\n",
                                             page->sessions.size(),
                                             page->total ? static_cast<long long>(*page->total) : -1LL,
                                             page->cursor ? 1 : 0, subscribed ? 1 : 0);
                            if (!subscribed) {
                                subscribed = true;
                                subscribed_at = steady_secs();
                                failures = 0;
                                std::lock_guard<std::mutex> lock(catalog->mu);
                                catalog->breaker.note_answered();
                            }
                            if (page->whole_snapshot()) {
                                // Too old to page. The snapshot replaces,
                                // pending pushes it supersedes go, and the
                                // feed is not live: nothing says deltas
                                // follow a legacy serve.
                                pending = fleet::DeltaCoalescer{};
                                flush_at.reset();
                                fleet::DeltaBatch batch;
                                batch.upserts = std::move(page->sessions);
                                CatalogUpdate update =
                                    JournalClient::fold_catalog_delta(
                                        *catalog, std::move(batch), true);
                                if (sink.on_update)
                                    sink.on_update(std::move(update));
                            } else {
                                set_live(true);
                                pending.add(std::move(page->sessions), {});
                                if (pending.over_budget()) {
                                    stream_budget::stats()
                                        .catalog_byte_flushes.fetch_add(
                                            1, std::memory_order_relaxed);
                                    deliver();
                                } else if (!flush_at)
                                    flush_at = steady_secs() + fleet::kFeedCoalesceSecs;
                            }
                        } else if (type == "fleet_delta") {
                            std::vector<json> upserts;
                            std::vector<std::string> removed;
                            if (msg.contains("upserts") && msg.at("upserts").is_array())
                                for (auto& row : msg["upserts"])
                                    upserts.push_back(std::move(row));
                            if (std::getenv("HANABI_DUMP"))
                                std::fprintf(stderr, "[catalog] feed delta upserts=%zu removed=%zu\n",
                                             upserts.size(),
                                             msg.contains("removed") && msg.at("removed").is_array() ? msg.at("removed").size() : 0);
                            if (msg.contains("removed") && msg.at("removed").is_array())
                                for (const json& id : msg.at("removed"))
                                    if (id.is_string())
                                        removed.push_back(id.get<std::string>());
                            pending.add(std::move(upserts), std::move(removed));
                            if (pending.over_budget()) {
                                stream_budget::stats()
                                    .catalog_byte_flushes.fetch_add(
                                        1, std::memory_order_relaxed);
                                deliver();
                            } else if (!flush_at)
                                flush_at = steady_secs() + fleet::kFeedCoalesceSecs;
                        }
                    }
                    budget_overflow = q.budget_overflowed();
                    if (subscribed) {
                        deliver();
                        short_lived =
                            steady_secs() - subscribed_at < fleet::kFeedShortLivedSecs;
                    }
                }
            }
            set_live(false);
            if (stopped->load()) return;
            if (subscribed && (!short_lived || budget_overflow)) {
                // An overflow is this client asking for a fresh connection,
                // not the server refusing one. Counting it as a failure
                // would let a busy fleet talk the feed into giving up.
                failures = 0;
                continue;  // it ran, then dropped: redial at once
            }
            // A connection that drops inside half a minute counts too, or
            // a proxy that hangs up on every subscribe gets redialled at
            // the rate it answers, one opening page each time.
            if (++failures >= fleet::kFeedMaxFailures) return;
            if (!sleep_unless_stopped(fleet::feed_backoff_base(failures) *
                                          jitter_between(0.7, 1.3),
                                      *stopped))
                return;
        }
    });
    return sub;
}

// --- The non-activating events route ---------------------------------------
//
// `GET /sessions/{id}/events` claims no residency, takes no lease and
// rebinds no harness, which is the only reason speculative reads may use
// it. The socket's `page` verb is post-attach, and attaching activates:
// one activation a session, hundreds of times, to warm a cache or build a
// search corpus is exactly the cost these reads must not pay.
//
// The route parses strictly. The cursor is `cursor`, never `after`; a
// limit outside 1...500 is refused rather than clamped, so it is clamped
// here; the reply's cursor is `next_cursor`; and `has_more`, not an empty
// page, says whether more follows, because a filtered page can be empty
// while its cursor advances. The credential rides the configured credential header,
// the one header the route reads.

namespace journal {

std::string events_path(const std::string& id, std::uint64_t cursor, int limit) {
    return "/sessions/" + percent_encode(id) +
           "/events?cursor=" + std::to_string(cursor) +
           "&limit=" + std::to_string(std::clamp(limit, 1, 500));
}

EventsPage events_page_from_reply(const nlohmann::json& reply,
                                  std::uint64_t cursor, int limit) {
    EventsPage out;
    out.next_cursor = cursor;
    if (!reply.is_object()) return out;
    if (reply.contains("events") && reply.at("events").is_array())
        out.events.assign(reply.at("events").begin(), reply.at("events").end());
    if (reply.contains("next_cursor") && reply.at("next_cursor").is_number_integer() &&
        reply.at("next_cursor").get<std::int64_t>() >= 0)
        out.next_cursor =
            static_cast<std::uint64_t>(reply.at("next_cursor").get<std::int64_t>());
    else if (reply.contains("next_cursor") &&
             reply.at("next_cursor").is_number_unsigned())
        out.next_cursor = reply.at("next_cursor").get<std::uint64_t>();
    else
        for (const json& row : out.events)
            if (row.is_object() && row.contains("seq") &&
                row.at("seq").is_number_integer() &&
                row.at("seq").get<std::int64_t>() > 0)
                out.next_cursor = std::max(
                    out.next_cursor,
                    static_cast<std::uint64_t>(row.at("seq").get<std::int64_t>()));
    out.has_more = reply.contains("has_more") && reply.at("has_more").is_boolean()
                       ? reply.at("has_more").get<bool>()
                       : static_cast<int>(out.events.size()) >= limit;
    return out;
}

// The searchable words one page of journal rows contributes. A row is not
// an event: every string worth keeping lives one level in, under `event`,
// and reading the row as the event yields an empty corpus that still
// records itself as current.
std::vector<std::string> searchable_lines(const std::vector<nlohmann::json>& rows) {
    namespace hs = hanabi::search;
    std::vector<std::string> out;
    for (const json& row : rows) {
        const json& event = obj_at(row, "event");
        if (event.empty()) continue;
        const std::string type = str_or(event, "type", "");
        const std::string seq =
            row.contains("seq") && row.at("seq").is_number()
                ? std::to_string(row.at("seq").get<std::int64_t>())
                : "";
        const auto add = [&](hs::LineKind kind, const std::string& text) {
            if (!text.empty()) out.push_back(hs::encode_digest_line(kind, text, seq));
        };
        // Tagged by what the line IS, because find-in-conversation can
        // paint only user and assistant text. A digest that flattened
        // tool output into prose promised matches no surface could show;
        // search/message_index.h holds the rule this tagging serves.
        if (type == "user_input") {
            add(str_or(event, "origin", "") == "delivery" ? hs::LineKind::Status
                                                           : hs::LineKind::You,
                str_or(event, "text", ""));
        } else if (type == "block") {
            const json& block = obj_at(event, "block");
            const std::string kind = str_or(block, "kind", "");
            if (kind == "text") add(hs::LineKind::Agent, str_or(block, "text", ""));
            else if (kind == "thinking")
                add(hs::LineKind::Thinking, str_or(block, "text", ""));
            // A tool_use block is the announcement; tool_intent carries
            // the call itself, and keeping both would index it twice.
        } else if (type == "tool_intent") {
            std::string text = str_or(event, "tool", "");
            const std::string input = str_or(event, "input", "");
            if (!input.empty()) text += (text.empty() ? "" : " ") + input;
            add(hs::LineKind::Tool, text);
        } else if (type == "tool_result") {
            add(hs::LineKind::Tool,
                str_or(obj_at(obj_at(event, "outcome"), "content"), "text", ""));
        } else if (type == "status_reported") {
            add(hs::LineKind::Status, str_or(event, "headline", ""));
        } else {
            // Everything else worth finding -- notices, deliveries,
            // artifacts, plans -- is status prose, never speech.
            std::string line;
            const auto join = [&](const std::string& value) {
                if (value.empty()) return;
                if (!line.empty()) line += ' ';
                line += value;
            };
            for (const char* key : {"text", "title", "subject", "headline",
                                    "name", "body", "message", "prompt"})
                join(str_or(event, key, ""));
            for (const char* key : {"status", "delta", "result"}) {
                const json& nested = obj_at(event, key);
                for (const char* inner : {"text", "subject", "headline", "name"})
                    join(str_or(nested, inner, ""));
            }
            add(hs::LineKind::Status, line);
        }
    }
    return out;
}

}  // namespace journal

namespace {

struct EventsFailure {
    std::string message;
    int status = 0;
    bool auth = false;
    bool barren = false;
};

// One page, or the typed reason there is none. A 404 and a coded refusal
// are the route's own answer about that session; everything else may be
// the route, and a sweep counts only the second kind toward its cutoff.
Result<journal::EventsPage> read_events_page(journal::TokenCache& auth,
                                                const std::string& id,
                                                std::uint64_t cursor, int limit,
                                                EventsFailure* failure) {
    const auto fail = [&](EventsFailure f) {
        if (failure != nullptr) *failure = f;
        return Result<journal::EventsPage>::failure(f.message);
    };
    const auto& cfg = auth.config();
    std::string auth_err;
    const auto token = auth.get(&auth_err);
    if (token.empty())
        return fail({"could not mint a credential: " + auth_err, 0, false, false});
    httplib::Client client(("http://" + cfg.host).c_str());
    hanabi::net::no_sigpipe(client);
    if (!cfg.proxy_host.empty() && cfg.proxy_port > 0)
        client.set_proxy(cfg.proxy_host.c_str(), cfg.proxy_port);
    client.set_connection_timeout(5, 0);
    client.set_read_timeout(30, 0);
    httplib::Headers headers{{cfg.credential_header, token.value},
                             {"User-Agent", journal::user_agent()}};
    add_app_id_header(headers, cfg);
    auto res = client.Get(journal::events_path(id, cursor, limit).c_str(), headers);
    if (!res) return fail({"could not reach the events route", 0, false, false});
    if (res->status != 200) {
        // The code rides a header, so it never met the frame translator.
        // Left in the server's spelling it matches nothing this client
        // knows, and an allowlist refusal reads as generic weather.
        const std::string code = wire_names::inbound_code(
            res->get_header_value(cfg.error_code_header), vocabulary(cfg));
        const std::string refused = journal::app_id_refusal_message(
            code, res->get_header_value(cfg.app_id_state_header),
            "reading conversation history");
        EventsFailure f;
        f.status = res->status;
        f.auth = code.empty() && (res->status == 401 || res->status == 403);
        f.barren = !code.empty() || res->status == 404;
        f.message = !refused.empty() ? refused
                    : res->status == 404
                        ? "the server has no record of that conversation"
                        : "the events route refused the request (HTTP " +
                              std::to_string(res->status) +
                              (code.empty() ? ")" : ", " + code + ")");
        return fail(f);
    }
    // The same frames the socket pages, over HTTP: they get the same
    // vocabulary, or a warm transcript loses exactly the fields the
    // socket kept.
    const json reply = json::parse(
        wire_names::inbound_text(res->body, vocabulary(cfg)), nullptr, false);
    if (reply.is_discarded() || !reply.is_object())
        return fail({"the events route sent a reply this build could not read",
                     200, false, false});
    return Result<journal::EventsPage>::success(
        journal::events_page_from_reply(reply, cursor, std::clamp(limit, 1, 500)));
}

}  // namespace

Result<TranscriptTail> JournalClient::read_transcript_tail(const std::string& id,
                                                              int limit) {
    // Forward from the journal start, keeping the last `limit` rows. A seq
    // is not an event count -- 656 durable events can spread over 264,653
    // seqs -- so starting `limit` below the head returns almost nothing
    // and calls it the newest. Every early exit refuses, because a window
    // missing rows off the new end cannot be described honestly.
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::uint64_t cursor = 0;
        std::vector<json> window;
        bool dropped = false;
        EventsFailure failure;
        bool failed = false;
        for (int pages = 0; pages < 40; ++pages) {
            auto page = read_events_page(auth_, id, cursor, 500, &failure);
            if (!page.ok) { failed = true; break; }
            for (json& row : page.value.events) window.push_back(std::move(row));
            if (static_cast<int>(window.size()) > limit) {
                window.erase(window.begin(),
                             window.end() - std::max(limit, 0));
                dropped = true;
            }
            if (!page.value.has_more) { cursor = page.value.next_cursor; break; }
            if (page.value.next_cursor <= cursor) {
                failure = {"the events route stopped sending that conversation "
                           "partway through", 200, false, false};
                failed = true;
                break;
            }
            cursor = page.value.next_cursor;
            if (pages == 39) {
                failure = {"that conversation is too long for a bounded warm",
                           200, false, false};
                failed = true;
            }
        }
        if (failed) {
            // One auth retry with a fresh credential, the contract the
            // export path keeps: a token that expired while the app sat
            // idle is the likeliest failure and the recoverable one.
            if (failure.auth && attempt == 0) { auth_.invalidate(); continue; }
            auto out = Result<TranscriptTail>::failure(failure.message);
            out.value.http_status = failure.status;
            out.value.auth_failure = failure.auth;
            out.value.barren = failure.barren;
            return out;
        }
        TranscriptTail tail;
        tail.complete = !dropped;
        tail.session.summary.id = id;
        json frames = json::array();
        for (const json& row : window) {
            const json& event = obj_at(row, "event");
            if (event.empty()) continue;
            // A mode change in the window is positive evidence; no frame
            // at all is not Standard, because no hello seeded this read.
            if (str_or(event, "type", "") == "control_mode_changed" &&
                event.contains("to")) {
                json wrapped = {{"control_modes", event.at("to")}};
                apply_control_modes_from(wrapped, tail.session.summary);
            }
            json frame = {{"frame", "durable"}, {"event", event}};
            if (row.contains("seq")) frame["seq"] = row.at("seq");
            if (row.contains("created_at_unix_ms"))
                frame["created_at_unix_ms"] = row.at("created_at_unix_ms");
            frames.push_back(std::move(frame));
        }
        journal::install_paged_transcript(
            json{{"type", "page"}, {"frames", std::move(frames)}}.dump(),
            tail.session);
        tail.session.has_more_older = dropped;
        return Result<TranscriptTail>::success(std::move(tail));
    }
    return Result<TranscriptTail>::failure("the events route did not answer");
}

Result<SearchHarvest> JournalClient::read_search_text(const std::string& id,
                                                         std::uint64_t after,
                                                         int max_events) {
    std::uint64_t cursor = after;
    std::vector<std::string> lines;
    int read = 0;
    bool complete = false;
    while (read < max_events) {
        EventsFailure failure;
        auto page = read_events_page(auth_, id, cursor, 500, &failure);
        if (!page.ok) {
            // A failure after something was collected still returns what
            // it has; the cursor resumes from where it stopped. A failure
            // with nothing is typed, never an empty session in disguise.
            if (read == 0 && cursor <= after) {
                auto out = Result<SearchHarvest>::failure(failure.message);
                out.value.http_status = failure.status;
                out.value.auth_failure = failure.auth;
                out.value.barren = failure.barren;
                return out;
            }
            break;
        }
        read += static_cast<int>(page.value.events.size());
        for (std::string& line : journal::searchable_lines(page.value.events))
            lines.push_back(std::move(line));
        const bool advanced = page.value.next_cursor > cursor;
        cursor = std::max(cursor, page.value.next_cursor);
        complete = !page.value.has_more;
        if (!page.value.has_more || !advanced) break;
    }
    SearchHarvest out;
    out.cursor = cursor;
    out.answered = read > 0 || cursor > after;
    out.complete = complete;
    for (const std::string& line : lines) {
        if (!out.text.empty()) out.text += '\n';
        out.text += line;
    }
    return Result<SearchHarvest>::success(std::move(out));
}

Result<CreateOutcome> JournalClient::create_with_message(
    const OutgoingMessage& message, const StreamSink& sink) {
    // The typed name when there is one; else, with automatic naming on, no
    // title at all -- an empty title is omitted by create_command_json, and
    // that omission is what lets the server name the thread (iss-xxxx; the
    // reference's ThreadTitle.createTitle). Off, the prompt's first line.
    const std::string title = api::create_title::for_create(
        message.title, message.text, message.auto_name_threads,
        !message.attachments.empty());
    std::string error;
    const std::string reply = round_trip(
        journal::create_command_json(title, message.node_id, message.launch),
        "created",
        &error, kForkTimeoutSecs);
    if (reply.empty()) return Result<CreateOutcome>::failure(error);
    CreateOutcome outcome;
    outcome.session_id = journal::parse_created_session_id(reply);
    if (outcome.session_id.empty())
        return Result<CreateOutcome>::failure(
            "created reply had no destination session id");
    if (!message.node_id.empty()) {
        const auto attached = attach_node(outcome.session_id, message.node_id);
        if (!attached.ok)
            return Result<CreateOutcome>::failure(
                "the thread was created but its node could not be attached: " +
                attached.error);
    }
    const MessagePost posted =
        post_message(outcome.session_id, message, "after_tool_round", sink);
    outcome.input_accepted = posted.accepted;
    if (!posted.accepted) outcome.input_failure = posted.failure;
    return Result<CreateOutcome>::success(std::move(outcome));
}

Result<std::string> JournalClient::fork_session(
    const std::string& session_id) {
    std::string error;
    const std::string reply =
        round_trip(journal::fork_command_json(session_id), "created", &error,
                   kForkTimeoutSecs);
    if (reply.empty()) return Result<std::string>::failure(error);
    const std::string id = journal::parse_created_session_id(reply);
    if (id.empty())
        return Result<std::string>::failure(
            "created reply had no destination session id");
    return Result<std::string>::success(id);
}

Result<std::string> JournalClient::fork_with_prompt(
    const std::string& session_id, const std::string& prompt,
    const std::string& title) {
    std::string capability_error;
    Session source;
    const std::string hello =
        attach_and_page(session_id, 1, &source, &capability_error);
    if (hello.empty()) return Result<std::string>::failure(capability_error);
    if (std::find(source.capabilities.begin(), source.capabilities.end(),
                  "fork_with_prompt_v1") == source.capabilities.end())
        return Result<std::string>::failure(
            "this session does not support BTW forks");

    std::string error;
    const std::string reply = round_trip(
        journal::fork_with_prompt_command_json(session_id, prompt, title),
        "created", &error, kForkTimeoutSecs);
    if (reply.empty()) return Result<std::string>::failure(error);
    const std::string id = journal::parse_created_session_id(reply);
    if (id.empty())
        return Result<std::string>::failure(
            "created reply had no destination session id");
    return Result<std::string>::success(id);
}

Result<CreateOutcome> JournalClient::fork_with_message(
    const std::string& session_id, const OutgoingMessage& message,
    const std::string& title, const StreamSink& sink) {
    if (message.attachments.empty()) {
        auto created = fork_with_prompt(session_id, message.text, title);
        if (!created.ok) return Result<CreateOutcome>::failure(created.error);
        CreateOutcome outcome;
        outcome.session_id = std::move(created.value);
        return Result<CreateOutcome>::success(std::move(outcome));
    }
    auto created = fork_session(session_id);
    if (!created.ok) return Result<CreateOutcome>::failure(created.error);
    CreateOutcome outcome;
    outcome.session_id = std::move(created.value);
    const MessagePost posted =
        post_message(outcome.session_id, message, "after_tool_round", sink);
    outcome.input_accepted = posted.accepted;
    if (!posted.accepted) outcome.input_failure = posted.failure;
    return Result<CreateOutcome>::success(std::move(outcome));
}

namespace journal {

namespace {

// The shipped SessionEvent vocabulary minus what parse_page_frames renders.
// A tag in neither place is one this build has never seen, and that one
// draws an Unsupported row instead of vanishing.
// Facts the wire carries that this build does not draw yet. Questions,
// personal-memory access, and a hosted session's in-process agents want real
// arms of their own; the rest sit undecided in the reference too, with the
// ruling owed written down there. Naming them here is what keeps a dropped
// fact from looking like a tag nobody has seen, and each one leaves a drift
// line the first time it arrives.
bool is_unsupported_wire_event(const std::string& type) {
    static const std::set<std::string> kUnsupported = {
        "automation_run_requested",
        "channels.sensitive_posting_granted", "context.personal_memory_access_changed",
        "family.child_spawn_stop_owed", "family.verdict_recorded", "handoff_refused",
        "harness_binding.hosted_view_cursor_recorded", "harness_binding.subagent_ended",
        "harness_binding.subagent_started", "inference.model_routing_chosen",
        "interaction.elicitation_extended", "interaction.external_approval_changed",
        "interaction.question_closed", "interaction.question_opened",
        "interaction.question_set_aside", "internet_level_changed",
        "lifecycle.budget_breached", "lifecycle.budget_restored",
        "lifecycle.exec_requested", "lifecycle.rewind_boundary",
        "lifecycle.session_retired", "tenant_changed", "voice_turn",
    };
    return kUnsupported.count(type) != 0;
}

bool is_silent_wire_event(const std::string& type) {
    static const std::set<std::string> kSilent = {
        "session_created", "options_changed", "session_renamed",
        "reply_target_configured", "epoch_change_started",
        "epoch_change_completed", "run_resumed", "input_applied",
        "model_call_started", "model_call_settled",
        "model_call_superseded", "model_call_fallback",
        "tool_approval_requested", "tool_approval_resolved",
        "task_retagged", "task_cancel_requested", "context_contributed",
        "mcp_tool_enabled", "mcp_tool_disabled",
        "working_context_changed", "node_lease_renewed", "node_lease_expiring",
        "node_lease_close_noticed", "node_grant_issued", "harness_bound",
        "harness_unbound", "harness_tuning_delivered", "harness_transcript",
        "subscription_removed", "subscription_checkpoint",
        "outbound_enqueued", "outbound_settled", "channel_message_received",
        "channel_reply_delivered", "compact_requested", "compact_applied",
        "artifact_metadata_updated",
        // Registration is the artifact store's own bookkeeping, and it
        // says nothing about whether this reader was shown anything.
        // artifact_created and artifact_version_added make a version
        // known, artifact_shown is the one event that puts a row in the
        // transcript, and a registration that never gets shown must not
        // invent one. It used to sit with the undecided tags, which drew
        // its wire name as a muted row and left a drift line beside every
        // artifact a session made.
        "artifacts.artifact_registered", "noop", "block_delta",
        "tool_output", "compaction_started", "usage_delta", "telemetry",
        "reply_handled", "session_halted", "session_resumed",
        "option_defaults_changed", "child_elicitation_notice", "confinement_changed",
        "control_mode_changed", "channel_replies_paused",
        "channel_replies_resumed", "tool_checkpoint",
        "elicitation_notice_settled", "child_elicitation_update",
        "admin_action", "refs_discovered", "container_changed",
        "session_archived", "session_unarchived",
        "legacy_archive_authority_consumed", "halt_mark_arrived", "checkpoint_chunk", "options.harness_config_set",
        "options.harness_config_resolved", "task_progress",
        // The server's own bookkeeping lane (its classifier, policy 32, as
        // the reference's generated lane carried it on 2026-12-19), for the
        // tags no arm above handles. These are rows the platform keeps for
        // its own books, and a reader was never meant to see one. A tag with
        // an arm keeps its row whatever lane it is on, which is why
        // task_detached left this list: the parser folds it.
        "automation_task_semantic_callback_deferred",
        "automation_task_semantic_callback_invalid_request",
        "automation_task_semantic_callback_settled",
        "automation_task_semantic_completion_check_started",
        "automation_task_semantic_completion_inconclusive",
        "automation_task_semantic_completion_recorded", "channel_input_mirrored",
        "compaction_context_added", "experiment_assigned", "experiment_serving_changed",
        "family.fork_recorded", "handoff_requested",
        "harness_binding.background_work_reported", "harness_binding.components_installed",
        "harness_binding.host_acquired", "harness_binding.host_requested",
        "harness_binding.session_instructions_laid", "harness_binding.subagent_call",
        "hosted_catalog_reported", "interaction.sensitive_continuation_owed",
        "interaction.sensitive_continuation_refused",
        "interaction.sensitive_continuation_started",
        "interaction.sensitive_handoff_notice_published",
        "interaction.sensitive_handoff_posting_approved", "lifecycle.creation_ended",
        "lifecycle.hidden_changed", "lifecycle.owner_viewed",
        "options.components_resolved", "options.narration_latched",
        "personal_memory_saved", "personal_memory_scheduled", "recap_requested",
        "session_deleted", "session_observer_callback_deferred",
        "session_observer_callback_invalid_request", "session_observer_callback_settled",
        "session_restored", "status.element_share_failed",
        "status.element_share_requested", "status.element_shared", "status.finish_checked",
        "status.finish_follow_up_refused", "status.finish_follow_up_started",
        "status.resume_scheduled", "summary_recorded", "summary_scheduled",
        "tool_retry_claimed", "tool_retry_held", "tools.call_context",
        "tools.plugin_hook_intent", "tools.plugin_hook_settled", "tools.result_rewritten",
        "turn.prompt_judged",
    };
    return kSilent.count(type) > 0;
}

SessionPlanStep::Status plan_status(const std::string& value) {
    if (value == "pending") return SessionPlanStep::Status::Pending;
    if (value == "in_progress") return SessionPlanStep::Status::InProgress;
    if (value == "completed") return SessionPlanStep::Status::Completed;
    if (value == "cancelled") return SessionPlanStep::Status::Cancelled;
    if (!value.empty()) wire::note_drift("plan_status", value);
    return SessionPlanStep::Status::Unknown;
}

GoalPhase goal_phase(const std::string& value) {
    if (value == "active") return GoalPhase::Active;
    if (value == "paused") return GoalPhase::Paused;
    if (value == "blocked") return GoalPhase::Blocked;
    if (value == "completed") return GoalPhase::Completed;
    if (value == "cleared") return GoalPhase::Cleared;
    if (!value.empty()) wire::note_drift("goal_phase", value);
    return GoalPhase::Unknown;
}

std::optional<SessionPlan> plan_from_json(const json& value) {
    if (!value.is_object() || !value.contains("steps") ||
        !value.at("steps").is_array() || value.at("steps").empty())
        return std::nullopt;
    SessionPlan plan;
    plan.title = str_or(value, "title", "");
    plan.revision = int_or(value, "revision", 0);
    for (const auto& item : value.at("steps")) {
        if (!item.is_object()) continue;
        SessionPlanStep step;
        step.id = str_or(item, "id", "");
        step.text = str_or(item, "text", str_or(item, "step", ""));
        step.note = str_or(item, "note", "");
        step.status = plan_status(str_or(item, "status", ""));
        plan.steps.push_back(std::move(step));
    }
    if (plan.steps.empty()) return std::nullopt;
    return plan;
}

std::optional<SessionGoal> goal_from_json(const json& value) {
    if (!value.is_object()) return std::nullopt;
    SessionGoal goal;
    goal.objective = str_or(value, "objective", "");
    goal.done_when = str_or(value, "done_when", "");
    goal.phase = goal_phase(str_or(value, "phase", ""));
    goal.note = str_or(value, "note", "");
    goal.set_by = str_or(value, "set_by", "");
    goal.revision = int_or(value, "revision", 0);
    if (goal.objective.empty() && goal.phase == GoalPhase::Unknown)
        return std::nullopt;
    return goal;
}

std::string plan_line(const SessionPlan& plan, const std::string& explanation = "") {
    std::string out;
    if (!explanation.empty()) out = explanation + " — ";
    if (!plan.title.empty()) out += plan.title + " — ";
    out += std::to_string(plan.completed()) + " of " +
           std::to_string(plan.steps.size());
    if (const auto* current = plan.current(); current && !current->text.empty())
        out += " — " + current->text;
    return out;
}

std::string goal_line(const SessionGoal& goal) {
    std::string phase;
    switch (goal.phase) {
        case GoalPhase::Active: break;
        case GoalPhase::Paused: phase = "paused"; break;
        case GoalPhase::Blocked: phase = "blocked"; break;
        case GoalPhase::Completed: phase = "completed"; break;
        case GoalPhase::Cleared: phase = "cleared"; break;
        case GoalPhase::Unknown: phase = "updated"; break;
    }
    if (phase.empty()) return goal.objective;
    if (goal.objective.empty()) return phase;
    return phase + " — " + goal.objective;
}

void apply_plan_goal_state(const json& state, Session& out) {
    out.plan = state.contains("plan") ? plan_from_json(state.at("plan"))
                                      : std::nullopt;
    out.goal = state.contains("goal") ? goal_from_json(state.at("goal"))
                                      : std::nullopt;
}

bool unsigned_or_absent(const json& j, const char* key, std::uint64_t* out) {
    if (!j.contains(key) || j.at(key).is_null()) return true;
    const json& v = j.at(key);
    if (!v.is_number_unsigned()) return false;
    *out = v.get<std::uint64_t>();
    return true;
}

bool element_facts_from_value(const json& value, ElementFacts* out) {
    if (!value.is_object()) return false;
    ElementFacts f;
    f.instance = str_or(value, "instance", "");
    if (!value.contains("revision") || !value.at("revision").is_number_unsigned())
        return false;
    f.revision = value.at("revision").get<std::uint64_t>();
    f.placement = str_or(value, "placement", "");
    if (!value.contains("element") || !value.at("element").is_string()) return false;
    f.element = value.at("element").get<std::string>();
    // A card without a projection still parses when it carries a tree (a
    // widget once vanished whole for lacking one); with neither, there is
    // nothing to draw and the degraded row is the honest answer.
    if (value.contains("projection") && value.at("projection").is_string())
        f.projection = elements::truncate_utf8(value.at("projection").get<std::string>(),
                                                elements::kProjectionMaxBytes);
    else if (!value.contains("tree"))
        return false;
    f.title = str_or(value, "title", "");
    if (!value.contains("run") || !value.at("run").is_number_unsigned()) return false;
    f.run = value.at("run").get<std::uint64_t>();
    const json& handle = obj_at(value, "artifact");
    f.artifact_id = str_or(handle, "artifact_id", "");
    f.artifact_version_id = str_or(handle, "version_id", "");
    f.artifact_url = str_or(value, "meta_artifact_url", "");
    // The annotated tree, kept whole. Past the byte cap it stays off the row
    // and the projection draws, the way the reference bounds it.
    f.tree_json = elements::tree_bytes(obj_at(value, "tree"));
    // A table's cells ride the tree's props (iss-xxxx).
    f.table_text = elements::table_text_from_props(f.element, obj_at(obj_at(value, "tree"), "p"));
    // A table nested in a Card (or any container) draws its rows in place of
    // the summary line the projection gave it.
    if (f.table_text.empty())
        f.table_text = elements::container_text_from_tree(f.element, f.projection, obj_at(value, "tree"));
    // Native kinds the reference drew as cards (element_kinds.h): their own
    // lines replace the projection; StatusDot also carries its tone.
    if (f.table_text.empty()) {
        auto native = elements::native_from_tree(f.element, obj_at(value, "tree"));
        f.table_text = native.text;
        f.native_tone = native.tone;
        f.chart_source = native.chart_source;
    }
    // A Chart nested in a container (Card, a Query's stamped template):
    // its plot rides along even when the container drew text lines.
    if (f.chart_source.empty())
        f.chart_source = elements::chart_source_from_tree(f.element, obj_at(value, "tree"));
    if (!elements::facts_are_readable(f)) return false;
    *out = std::move(f);
    return true;
}

ElementSeedOutcome fold_element_seed(const json& state, Session& out) {
    ElementSeedOutcome outcome;
    if (!state.contains("elements") || !state.at("elements").is_array())
        return outcome;
    for (const json& entry : state.at("elements")) {
        ElementFacts facts;
        std::uint64_t anchor = 0;
        if (!element_facts_from_value(entry, &facts) ||
            !unsigned_or_absent(entry, "anchor_seq", &anchor) || anchor == 0) {
            ++outcome.skipped;
            continue;
        }
        elements::fold_element(out.messages, facts, anchor, 0);
        ++outcome.folded;
    }
    return outcome;
}


std::string llm_model_of(const json& options) {
    return str_or(obj_at(options, "llm"), "model", "");
}

std::string llm_effort_of(const json& options) {
    return str_or(obj_at(options, "llm"), "effort", "");
}
int llm_autocompact_of(const json& options) {
    const json& llm = obj_at(options, "llm");
    if (!llm.contains("autocompact_pct") || !llm["autocompact_pct"].is_number_integer()) return 0;
    const int v = llm["autocompact_pct"].get<int>();
    return pins::admits_autocompact(v) ? v : 0;
}

void apply_serving_model_from_state(const json& state, Session& out) {
    Session::ServingModel m;
    m.harness_default = llm_model_of(obj_at(state, "option_defaults"));
    m.requested = llm_model_of(obj_at(state, "options"));
    m.model_pinned = !m.requested.empty();
    m.requested_effort = llm_effort_of(obj_at(state, "options"));
    m.autocompact_pct = llm_autocompact_of(obj_at(state, "options"));
    m.harness = str_or(state, "harness", "");
    m.selection = str_or(obj_at(obj_at(state,"options"),"llm"), "selection", "");
    m.fast = bool_or(obj_at(obj_at(state,"options"),"llm"), "fast", false);
    if (m.requested.empty()) m.requested = m.harness_default;
    const json& fb = obj_at(state, "model_fallback");
    const std::string to = str_or(fb, "to", "");
    if (!to.empty()) {
        if (m.requested.empty()) m.requested = str_or(fb, "from", "");
        m.serving = to;
        m.fallback = true;
    } else {
        m.serving = m.requested;
    }
    out.model = std::move(m);
}

}

ModelMenu parse_models_reply(const std::string& msg_json) {
    ModelMenu out;
    const json msg = json::parse(msg_json, nullptr, false);
    if (msg.is_discarded() || !msg.contains("harnesses") || !msg["harnesses"].is_array())
        return out;
    for (const json& h : msg["harnesses"]) {
        if (!h.is_object()) continue;
        ModelMenuHarness row;
        row.harness = str_or(h, "harness", "");
        row.offered = bool_or(h, "offered", true);
        row.automatic = bool_or(h, "automatic", bool_or(h, "automatic_routing", bool_or(h, "routing", false)));
        if (h.contains("models") && h["models"].is_array()) {
            for (const json& m : h["models"]) {
                if (!m.is_object()) continue;
                ModelMenuEntry e;
                e.key = str_or(m, "model_key", "");
                if (e.key.empty()) continue;
                e.name = str_or(m, "friendly_name", e.key);
                if (e.name.empty()) e.name = e.key;
                e.is_default = bool_or(m, "default", false);
                e.fast = bool_or(m, "fast", bool_or(m, "fast_available", false));
                const json& eff = obj_at(m, "effort");
                e.effort_default = str_or(eff, "default", "");
                if (eff.contains("supported") && eff["supported"].is_array())
                    for (const json& v : eff["supported"])
                        if (v.is_string()) e.efforts.push_back(v.get<std::string>());
                row.models.push_back(std::move(e));
            }
        }
        out.harnesses.push_back(std::move(row));
    }
    return out;
}

std::vector<NodeInfo> parse_nodes_reply(const std::string& msg_json) {
    std::vector<NodeInfo> out;
    const json msg = json::parse(msg_json, nullptr, false);
    if (msg.is_discarded() || !msg.contains("nodes") || !msg["nodes"].is_array())
        return out;
    for (const json& n : msg["nodes"]) {
        if (!n.is_object()) continue;
        NodeInfo info;
        info.id = str_or(n, "node_id", "");
        if (info.id.empty()) continue;
        const json& attrs = obj_at(n, "attributes");
        info.os = str_or(attrs, "os", "");
        info.host_class = str_or(attrs, "host_class", "");
        info.last_seen_ms = int_or(n, "last_seen_unix_ms", 0);
        out.push_back(std::move(info));
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const NodeInfo& a, const NodeInfo& b) {
                         return a.last_seen_ms > b.last_seen_ms;
                     });
    return out;
}

void parse_attached_nodes(const std::string& hello_json, Session& out) {
    const json hello = json::parse(hello_json, nullptr, false);
    if (hello.is_discarded()) return;
    const json& state = obj_at(hello, "state");
    out.attached_nodes.clear();
    if (!state.contains("attached_nodes") || !state["attached_nodes"].is_array())
        return;
    for (const json& n : state["attached_nodes"])
        if (n.is_string() && !n.get<std::string>().empty())
            out.attached_nodes.push_back(n.get<std::string>());
}

std::string create_command_json(const std::string& title,
                                const std::string& node_id,
                                const LaunchTuning& launch) {
    json command = {{"cmd", "create"}};
    if (!title.empty()) command["title"] = title;
    if (!launch.harness.empty()) command["harness"] = launch.harness;
    if (!node_id.empty())
        command["node"] = {{"existing", {{"node_id", node_id}}}};
    // `options.llm` is the create seam's own launch-tuning field (additive,
    // skip-if-empty: an untuned create carries no `options`). An empty knob
    // is OMITTED, never sent as "" or null -- absent means "the outer layers
    // (the user's server-side preference, the harness default) apply".
    json llm = json::object();
    if (!launch.model.empty()) llm["model"] = launch.model;
    if (!launch.effort.empty()) llm["effort"] = launch.effort;
    if (!launch.selection.empty()) llm["selection"] = launch.selection;
    if (launch.fast) llm["fast"] = true;
    // Only a boundary the wire admits (25..90, the journal server's
    // AUTOCOMPACT_PCT_RANGE); anything else is omitted, never sent.
    if (pins::admits_autocompact(launch.autocompactPct)) llm["autocompact_pct"] = launch.autocompactPct;
    if (!llm.empty()) command["options"] = {{"llm", llm}};
    // `options.control` (spec 130): transition authority is fixed at birth.
    // Sent only when asked for -- an omitted key and an empty `may_add` both
    // leave a Standard session with no switch later. Born Sensitive (the
    // reference's createTimeControl with bornSensitive) wins: in the set
    // from the first message, with nothing left to add.
    if (launch.bornSensitive)
        command["options"]["control"] = {{"initial_modes", json::array({"sensitive"})},
                                         {"may_add", json::array()}};
    else if (launch.allowSensitiveSwitch)
        command["options"]["control"] = {{"may_add", json::array({"sensitive"})}};
    return command.dump();
}

void parse_pending_compaction(const std::string& hello_json, Session& out) {
    out.pending_compaction.reset();
    out.compact_keys.clear();
    out.access = SessionAccess::Unknown;
    out.can_halt = false;
    const json hello = json::parse(hello_json, nullptr, false);
    if (hello.is_discarded() || !hello.is_object()) return;
    // hello.access rides the hello envelope, beside state (optional; a
    // token this build cannot name reads as Unknown, never as read-only).
    const std::string access = str_or(hello, "access", "");
    out.access = session_access_from_wire(access);
    if (!access.empty() && out.access == SessionAccess::Unknown)
        wire::note_drift("access", access);
    out.can_halt = capabilities_of(hello, out).has("halt_v1");
    const json& state = obj_at(hello, "state");
    const json& keys = obj_at(state, "compact_keys");
    if (keys.is_object())
        for (const auto& [k, v] : keys.items())
            if (v.is_number_integer()) out.compact_keys[k] = v.get<int64_t>();
    if (!state.contains("pending_compaction")) return;
    const json& pc = state.at("pending_compaction");
    if (!pc.is_object()) return;  // null = nothing owed
    PendingCompaction p;
    p.apply = str_or(pc, "apply", "after_tool_round");
    p.has_instructions = bool_or(pc, "has_instructions", false);
    p.request = int_or(pc, "request", 0);
    out.pending_compaction = std::move(p);
}

std::string compact_command_json(const CompactionRequest& request) {
    json p = {{"cmd", "compact"}};
    if (!request.apply.empty()) p["apply"] = request.apply;
    if (!request.instructions.empty()) p["instructions"] = request.instructions;
    if (!request.idempotency_key.empty()) p["idempotency_key"] = request.idempotency_key;
    return p.dump();
}

std::string input_command_json(const std::string& text, const std::string& apply,
                               const std::string& local_id,
                               bool idempotency_advertised) {
    json p = {{"cmd", "input"}, {"text", text}, {"apply", apply}};
    if (idempotency_advertised && !local_id.empty()) p["idempotency_key"] = local_id;
    return p.dump();
}

void parse_serving_model(const std::string& hello_json, Session& out) {
    const json hello = json::parse(hello_json, nullptr, false);
    if (hello.is_discarded()) return;
    apply_serving_model_from_state(obj_at(hello, "state"), out);
}

void parse_plan_goal_state(const std::string& hello_json, Session& out) {
    const json hello = json::parse(hello_json, nullptr, false);
    if (hello.is_discarded()) return;
    apply_plan_goal_state(obj_at(hello, "state"), out);
}

void parse_pending_asks(const std::string& hello_json, Session& out) {
    const json hello = json::parse(hello_json, nullptr, false);
    if (hello.is_discarded()) {
        out.pending_asks.clear();
        return;
    }
    out.pending_asks =
        elicitation::asks_from_state(obj_at(hello, "state"), out.summary.id);
}

bool element_facts_from_json(const std::string& element_json, ElementFacts* out) {
    const json value = json::parse(element_json, nullptr, false);
    if (value.is_discarded()) return false;
    return element_facts_from_value(value, out);
}

ElementSeedOutcome parse_element_state(const std::string& hello_json, Session& out) {
    const json hello = json::parse(hello_json, nullptr, false);
    out.elements_advertised =
        !hello.is_discarded() && capabilities_of(hello, out).has("elements_v1");
    if (hello.is_discarded()) return {};
    // The viewer's own element sends, so a control answered before this
    // attach reads as sent rather than asking again.
    out.element_sends.clear();
    const json& state = obj_at(hello, "state");
    static const json kNoSends = json::array();
    const json& sends = state.contains("element_sends") ? state.at("element_sends") : kNoSends;
    if (sends.is_array())
        for (const json& send : sends) {
            Session::ElementSendRecord record{str_or(send, "instance", ""),
                                              str_or(send, "event", ""),
                                              str_or(send, "id", "")};
            if (!record.instance.empty() && !record.event.empty())
                out.element_sends.push_back(std::move(record));
        }
    const ElementSeedOutcome outcome = fold_element_seed(obj_at(hello, "state"), out);
    // Each seeded send takes the revision its card stands at now, so a
    // re-emit revives the control instead of the seed settling it forever.
    for (auto& record : out.element_sends)
        for (const Message& m : out.messages) {
            if (m.kind != EventKind::Element) continue;
            if (m.element().instance == record.instance ||
                m.element().tree_json.find("\"i\":\"" + record.instance + "\"") !=
                    std::string::npos) {
                record.revision = m.element().revision;
                break;
            }
        }
    return outcome;
}

namespace {

struct ArtifactVersion {
    std::string file;
    std::string media_type;
    std::uint64_t size_bytes = 0;
    int file_count = 0;
};

struct KnownArtifact {
    std::string title;
    std::unordered_map<std::string, ArtifactVersion> versions;
};

ArtifactVersion artifact_version_from_json(const json& version) {
    ArtifactVersion out;
    const json& files = obj_at(obj_at(version, "source"), "payload");
    if (!files.contains("files") || !files.at("files").is_array() ||
        files.at("files").empty())
        return out;
    out.file_count = static_cast<int>(files.at("files").size());
    const json& first = files.at("files").front();
    if (!first.is_object()) return out;
    out.file = str_or(first, "path", "");
    out.media_type = str_or(first, "mime", "");
    out.size_bytes = static_cast<std::uint64_t>(
        std::max<int64_t>(0, int_or(first, "bytes_len", 0)));
    return out;
}

void note_artifact_version(
    std::unordered_map<std::string, KnownArtifact>& known, const json& e) {
    const std::string id = str_or(obj_at(e, "lineage"), "artifact_id", "");
    const json& version = obj_at(e, "version");
    const std::string vid = str_or(version, "version_id", "");
    if (id.empty() || vid.empty()) return;
    KnownArtifact& k = known[id];
    if (const std::string title = str_or(e, "title", ""); !title.empty())
        k.title = title;
    k.versions[vid] = artifact_version_from_json(version);
}

}

std::string artifact_size_label(std::uint64_t bytes) {
    char buf[32];
    if (bytes >= 1024ULL * 1024ULL * 10ULL)
        std::snprintf(buf, sizeof buf, "%llu MB",
                      static_cast<unsigned long long>(bytes / (1024ULL * 1024ULL)));
    else if (bytes >= 1024ULL * 1024ULL)
        std::snprintf(buf, sizeof buf, "%.1f MB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0));
    else if (bytes >= 1024ULL)
        std::snprintf(buf, sizeof buf, "%llu KB",
                      static_cast<unsigned long long>(bytes / 1024ULL));
    else
        std::snprintf(buf, sizeof buf, "%llu B",
                      static_cast<unsigned long long>(bytes));
    return buf;
}

std::string artifact_row_text(const ArtifactRef& ref) {
    std::string text = ref.media_type;
    if (ref.size_bytes > 0) {
        if (!text.empty()) text += "  \xc2\xb7  ";
        text += artifact_size_label(ref.size_bytes);
    }
    return text;
}

std::string delivery_label_for(const std::string& kind, const std::string& task_id) {
    if (kind == "goal_drive") return "goal driver";
    if (kind == "task") return task_id.empty() ? "task" : "task " + task_id;
    if (kind == "task_check") return task_id.empty() ? "task check" : "task check " + task_id;
    if (kind == "hook") return "hook output";
    if (kind == "delivery") return "subscription";
    if (kind == "task_cancel_notice") return "task cancelled";
    // The handoff brief that starts a receiving agent's first run, and a
    // hook whose re-issue ladder crossed its threshold with no outcome: each
    // keeps a row of its own (the reference's InputSourceKind, D123456789).
    if (kind == "handoff") return "handoff brief";
    if (kind == "hook_delay_notice") return "hook delayed";
    return "";
}

std::string undispatched_declared_calls_note(int declared, int dispatched) {
    const int left = declared - dispatched;
    if (declared <= 0 || left <= 0) return "";
    return std::to_string(left) + " of " + std::to_string(declared) + " declared call" +
           (declared == 1 ? "" : "s") + " did not run";
}

std::vector<Message> parse_page_frames(const std::string& msg_json) {
    json msg = json::parse(msg_json, nullptr, false);
    if (msg.is_discarded() || !msg.contains("frames") ||
        !msg["frames"].is_array())
        return {};

    std::vector<Message> out;
    // tool_result names the SEQ of the tool_intent it answers, and arrives
    // later -- sometimes much later. Remember where each intent's row landed so
    // the result can be folded back into it instead of appended as a stray row.
    std::unordered_map<int64_t, size_t> row_for_intent_seq;
    // Same trick for anything whose OUTCOME lands later and names the seq of
    // the intent that started it: a spawn settling, a peer message being
    // delivered. Seqs are unique across the journal, so one map serves both.
    // child_spawned carries the title and keys by child id instead.
    std::unordered_map<std::string, size_t> row_for_child_id;
    std::unordered_map<int64_t, size_t> row_for_outcome_seq;
    std::unordered_map<std::string, KnownArtifact> known_artifacts;
    int64_t last_run_started = 0;
    std::unordered_map<int64_t, int> declared_calls;
    std::unordered_map<int64_t, int> dispatched_calls;
    std::unordered_map<int64_t, size_t> first_row_of_run;
    std::unordered_map<std::string, size_t> row_for_call_id;
    std::unordered_map<int64_t, json> subscriptions;
    std::unordered_map<int64_t, size_t> row_for_ask_seq;
    std::unordered_map<int64_t, size_t> row_for_input_seq;
    std::unordered_set<int64_t> dropped_inputs;

    for (const json& f : msg["frames"]) {
        if (!f.is_object()) continue;
        const json& e = obj_at(f, "event");
        const std::string type = str_or(e, "type", "");
        const int64_t seq = int_or(f, "seq", 0);
        // Every history frame carries a real wall-clock stamp, unlike the
        // session list. Milliseconds on the wire, seconds in Message.
        const int64_t created_ms = int_or(f, "created_at_unix_ms", 0);
        const int64_t created = created_ms / 1000;

        const auto push = [&](Role role, std::string text) -> Message& {
            Message m;
            m.id = std::to_string(seq);
            m.role = role;
            m.text = std::move(text);
            m.created_at = created;
            out.push_back(std::move(m));
            return out.back();
        };
        // An event row: not speech, so it carries a KIND and a short label
        // rather than an author and a paragraph.
        const auto push_event = [&](EventKind kind, std::string label,
                                    std::string body) -> Message& {
            Message& m = push(Role::System, std::move(body));
            m.kind = kind;
            m.subtitle = std::move(label);
            return m;
        };

        if (type == "user_input") {
            std::string text = str_or(e, "text", "");
            const json& files = e.contains("files") && e.at("files").is_array()
                                    ? e.at("files")
                                    : json::array();
            if (text.empty() && files.empty()) continue;
            if (str_or(e, "origin", "") == "delivery") {
                const json& source = obj_at(e, "source");
                std::string task;
                if (source.contains("task")) {
                    const json& t = source.at("task");
                    if (t.is_number_integer()) task = std::to_string(t.get<int64_t>());
                    else if (t.is_string()) task = t.get<std::string>();
                }
                push_event(EventKind::Delivery,
                           delivery_label_for(str_or(source, "kind", ""), task),
                           std::move(text));
                continue;
            }
            Message& user = push(Role::User, std::move(text));
            // A shared session can name who actually wrote the row. The
            // shapes are read tolerantly and only when present: an absent
            // author is the reader, not a stranger with no name.
            {
                const json& author = obj_at(e, "author");
                user.author_id = str_or(author, "person_id", str_or(author, "id", str_or(e, "author_person_id", "")));
                if (user.author_id.empty() && int_or(author, "person_id", 0) > 0)
                    user.author_id = std::to_string(int_or(author, "person_id", 0));
                user.author_name = str_or(author, "name", str_or(e, "author_name", ""));
            }
            for (const json& file : files) {
                if (!file.is_object()) continue;
                Attachment attachment;
                attachment.file_id = str_or(file, "file_id", "");
                attachment.name = str_or(file, "name", "attachment");
                attachment.media_type =
                    str_or(file, "media_type", "application/octet-stream");
                if (!attachment.file_id.empty())
                    user.attachments.push_back(std::move(attachment));
            }
            row_for_input_seq[seq] = out.size() - 1;
        } else if (type == "queued_input_edited") {
            // The original row is immutable; this override is what the
            // model reads if the input is later applied, so it's what a
            // person should see too.
            const auto it = row_for_input_seq.find(int_or(e, "input", 0));
            if (it != row_for_input_seq.end()) out[it->second].text = str_or(e, "text", out[it->second].text);
        } else if (type == "lifecycle.exec_boundary") {
            push_event(EventKind::Status, "cleared",
                       "Conversation cleared \xe2\x80\x94 the transcript stays");
        } else if (type == "queued_input_dropped") {
            dropped_inputs.insert(int_or(e, "input", 0));
        } else if (type == "block") {
            const json& b = obj_at(e, "block");
            const std::string kind = str_or(b, "kind", "");
            // tool_use blocks are the model ANNOUNCING a call; the call itself
            // arrives as tool_intent with the same call_id. Rendering both
            // would double every tool row, so this side is dropped.
            if (kind == "text") {
                std::string text = str_or(b, "text", "");
                if (!text.empty()) push(Role::Assistant, std::move(text));
            } else if (kind == "thinking") {
                // Reasoning is real content, but it is not the answer. Mark it
                // so the renderer can fold or dim it rather than presenting it
                // as something the assistant said to you.
                std::string text = str_or(b, "text", "");
                if (!text.empty()) {
                    const int64_t began =
                        out.empty() ? 0 : out.back().created_at;
                    Message& m = push(Role::Assistant, std::move(text));
                    m.kind = EventKind::Thinking;
                    m.subtitle = "thinking";
                    if (created > 0 && began > 0 && created >= began)
                        m.thinking_duration_ms = (created - began) * 1000;
                }
            } else if (kind == "tool_use" && !str_or(b, "call_id", "").empty()) {
                // The announcement stands as the row until the intent folds
                // into it. If no intent ever arrives, the clock can finally
                // say the call was not executed instead of the row vanishing.
                Message& m = push(Role::Tool, readable_tool_input(str_or(b, "tool", ""),
                                                                   str_or(b, "input", "")));
                m.kind = EventKind::ToolCall;
                m.subtitle = str_or(b, "tool", "");
                row_for_call_id[str_or(b, "call_id", "")] = out.size() - 1;
            } else if (!kind.empty() && kind != "tool_use" &&
                       kind != "redacted_thinking") {
                wire::note_drift("block_kind", kind);
                push_event(EventKind::Unsupported,
                           "block:" + sanitized_wire_tag(kind), "");
            }
        } else if (type == "tool_intent") {
            Message* row = nullptr;
            if (const auto found = row_for_call_id.find(str_or(e, "call_id", ""));
                found != row_for_call_id.end() && !str_or(e, "call_id", "").empty()) {
                row = &out[found->second];
                row->text = readable_tool_input(str_or(e, "tool", ""), str_or(e, "input", ""));
            }
            Message& m = row != nullptr ? *row
                                        : push(Role::Tool,
                                               readable_tool_input(str_or(e, "tool", ""),
                                                                   str_or(e, "input", "")));
            m.kind = EventKind::ToolCall;
            m.subtitle = str_or(e, "tool", "");
            m.tool_intent_ms = created_ms;
            if (const auto k = tool_kinds::classify(m.subtitle);
                k == tool_kinds::Kind::Edit || k == tool_kinds::Kind::Write || k == tool_kinds::Kind::Step)
                m.tool_input = str_or(e, "input", "");
            m.tool_background = bool_or(e, "background", false);
            if (const json& task = obj_at(e, "task"); task.is_object()) {
                m.tool_background = str_or(task, "mode", "") == "background";
                m.tool_timeout_ms = int_or(task, "timeout_ms", 0);
                m.tool_check_ms = int_or(task, "check_ms", 0);
            }
            row_for_intent_seq[seq] = static_cast<size_t>(&m - out.data());
            if (const std::string call = str_or(e, "call_id", ""); call.rfind("tool_run:", 0) == 0) {
                const std::size_t colon = call.find(':', 9);
                if (colon != std::string::npos) {
                    const int64_t run = std::strtoll(call.substr(9, colon - 9).c_str(), nullptr, 10);
                    if (run > 0) ++dispatched_calls[run];
                }
            }
        } else if (type == "task_dispatched") {
            const int64_t task = int_or(e, "task", int_or(e, "intent", 0));
            auto it = row_for_intent_seq.find(task);
            if (it != row_for_intent_seq.end()) out[it->second].tool_dispatched_ms = created_ms;
        } else if (type == "task_detached") {
            auto it = row_for_intent_seq.find(int_or(e, "task", 0));
            if (it != row_for_intent_seq.end()) {
                out[it->second].tool_background = true;
                out[it->second].tool_detached_ms = created_ms;
            }
        } else if (type == "tool_node_selected") {
            // Which host the call actually ran on, and it arrives as its own
            // frame after the intent -- so like tool_result it is folded back
            // rather than rendered as a row of its own.
            auto it = row_for_intent_seq.find(int_or(e, "intent", 0));
            if (it != row_for_intent_seq.end())
                out[it->second].tool_node = str_or(e, "node_id", "");
        } else if (type == "tool_result") {
            const int64_t intent = int_or(e, "intent", 0);
            auto it = row_for_intent_seq.find(intent);
            if (it == row_for_intent_seq.end()) continue;  // intent off-page
            Message& m = out[it->second];
            const json& outcome = obj_at(e, "outcome");
            const std::string settled = str_or(outcome, "outcome", "");
            if (settled == "success" || settled == "completed") {
                m.tool_status = "completed";
            } else if (settled == "error" || settled == "failed" ||
                       settled == "failure") {
                m.tool_status = "failed";
            } else if (settled == "cancelled" || settled == "canceled" ||
                       settled == "interrupted" || settled == "timeout" ||
                       settled == "timed_out") {
                m.tool_status = settled;
            } else {
                // "Not success" used to mean failed, so the first outcome a
                // newer server added would wear the alarm glyph whatever it
                // meant. The call settled and its result is here; the word
                // for how is the part this build doesn't have.
                if (!settled.empty()) wire::note_drift("tool_outcome", settled);
                m.tool_status = "unknown"; // the ring, not the check "settled" draws
            }
            m.tool_result = str_or(obj_at(outcome, "content"), "text", "");
            // The row's own stamp stays the intent's: a tool row belongs where
            // the call was made, not where the answer landed.
            m.tool_settled_ms = created_ms;
            if (created_ms > 0 && m.tool_intent_ms > 0)
                m.tool_duration_ms = created_ms - m.tool_intent_ms;
            else if (created > 0 && m.created_at > 0)
                m.tool_duration_ms = (created - m.created_at) * 1000;
        } else if (type == "skill_invoked") {
            // The skill's own body is the whole SKILL.md and is prompt
            // material, not transcript material -- the row says which skill
            // loaded and where it came from.
            push_event(EventKind::Skill, str_or(e, "name", ""),
                       str_or(e, "source", ""));
        } else if (type == "child_spawn_intended") {
            const std::string child = str_or(e, "child", "");
            Message& m = push_event(EventKind::SubAgent, child,
                                    str_or(e, "prompt", ""));
            m.tool_status = "running";
            row_for_outcome_seq[seq] = out.size() - 1;
            if (!child.empty()) row_for_child_id[child] = out.size() - 1;
        } else if (type == "child_spawned") {
            // The title the child was actually given, which is the only
            // human-readable name a spawn ever gets. It arrives AFTER the
            // intent, so it replaces the id the row was holding.
            auto it = row_for_child_id.find(str_or(e, "child", ""));
            const std::string title = str_or(e, "title", "");
            if (it != row_for_child_id.end() && !title.empty())
                out[it->second].subtitle = title;
            else if (it == row_for_child_id.end())
                push_event(EventKind::SubAgent,
                           title.empty() ? str_or(e, "child", "") : title, "")
                    .tool_status = "running";
        } else if (type == "child_spawn_settled") {
            auto it = row_for_outcome_seq.find(int_or(e, "intent", 0));
            if (it == row_for_outcome_seq.end()) continue;  // intent off-page
            out[it->second].tool_status =
                str_or(obj_at(e, "outcome"), "outcome", "");
        } else if (type == "node_attached" || type == "node_detached" ||
                   type == "node_granted" || type == "node_released" ||
                   type == "node_reserved") {
            // The verb, stripped of its prefix: "attached", "detached", …
            push_event(EventKind::Node, str_or(e, "node_id", ""),
                       type.substr(std::string("node_").size()));
        } else if (type == "subscription_added" || type == "subscription_hook_intent" ||
                   type == "subscription_hook_settled") {
            // Kept for the delivery that later names it; never a row itself.
            const int64_t id = int_or(e, "subscription", int_or(e, "id", seq));
            if (type == "subscription_added") subscriptions[id] = e;
            else {
                json& held = subscriptions[id];
                if (!held.is_object()) held = json::object();
                held["hook_outcome"] = str_or(obj_at(e, "outcome"), "outcome",
                                              str_or(e, "outcome", type));
            }
        } else if (type == "subscription_delivered") {
            // How everything the platform puts INTO a session arrives: a
            // child settling, a timer firing, a peer session speaking. The
            // subscription and any child title on the page join here, so the
            // head names the source rather than only its kind.
            const int64_t id = int_or(e, "subscription", 0);
            const json empty = json::object();
            const auto held = subscriptions.find(id);
            std::string child_title;
            if (const auto child = row_for_child_id.find(str_or(obj_at(e, "key"), "child", ""));
                child != row_for_child_id.end())
                child_title = out[child->second].subtitle;
            const wake::Detail wake_detail = wake::from_delivery(
                e, held == subscriptions.end() ? empty : held->second, child_title);
            Message& m = push_event(EventKind::Delivery, wake_detail.label,
                                    str_or(e, "body", ""));
            m.wake_detail = wake_detail.tooltip;
        } else if (type == "message_enqueued") {
            Message& m = push_event(EventKind::Delivery,
                                    "to " + str_or(e, "to", ""),
                                    str_or(e, "body", ""));
            m.tool_status = "running";
            row_for_outcome_seq[seq] = out.size() - 1;
        } else if (type == "message_delivered") {
            auto it = row_for_outcome_seq.find(int_or(e, "intent", 0));
            if (it == row_for_outcome_seq.end()) continue;  // intent off-page
            out[it->second].tool_status =
                str_or(obj_at(e, "outcome"), "outcome", "");
        } else if (type == "notice") {
            const std::string notice_kind = str_or(e, "kind", "");
            if (!notice_kind.empty() && !notice_kinds::is_known(notice_kind))
                wire::note_drift("notice_kind", notice_kind);
            Message& m = push_event(EventKind::Notice, notice_kind,
                                    str_or(e, "message", ""));
            if (e.contains("info") && !e.at("info").is_null())
                m.notice_info = e.at("info").is_string() ? e.at("info").get<std::string>()
                                                         : e.at("info").dump(2);
        } else if (type == "elicitation_requested") {
            Message& m = push_event(EventKind::Ask, str_or(e, "tool", ""),
                                    str_or(e, "message", ""));
            AskFacts& ask = m.ask_mut();
            ask.kind = str_or(e, "kind", "");
            ask.tool = str_or(e, "tool", "");
            ask.child_session = str_or(e, "session", "");
            // The questions themselves belong to the dock; the record keeps
            // the message and, when the schema names prompts plainly, those
            // prompts under it rather than a JSON schema nobody can read.
            for (const auto& q : elicitation::parse_schema(str_or(e, "requested_schema", ""), {})) {
                if (q.prompt.empty()) continue;
                if (!m.text.empty()) m.text += "\n";
                m.text += q.prompt;
            }
            if (m.text.empty()) m.text = ask.tool;
            row_for_ask_seq[seq] = out.size() - 1;
        } else if (type == "elicitation_resolved") {
            const int64_t ask_seq = int_or(e, "elicitation", 0);
            auto it = row_for_ask_seq.find(ask_seq);
            if (it == row_for_ask_seq.end()) {
                // The request was off this page. The settlement still
                // happened here, so it gets its own record.
                Message& m = push_event(EventKind::Ask, "", "");
                m.id = std::to_string(ask_seq > 0 ? ask_seq : seq);
                it = row_for_ask_seq.emplace(ask_seq, out.size() - 1).first;
            }
            AskFacts& ask = out[it->second].ask_mut();
            ask.action = str_or(e, "action", "cancel");
            ask.by = str_or(obj_at(e, "by"), "by", str_or(e, "by", ""));
            ask.settled_at = created;
            if (e.contains("content"))
                ask.answer = elicitation::answered_summary(
                    e.at("content").is_string() ? e.at("content").get<std::string>()
                                                : e.at("content").dump());
        } else if (type == "status_reported") {
            push_event(EventKind::Status, str_or(e, "state", ""),
                       str_or(e, "headline", ""));
        } else if (type == "plan_updated") {
            if (auto plan = plan_from_json(obj_at(e, "plan")))
                push_event(EventKind::Plan, "",
                           plan_line(*plan, str_or(e, "explanation", "")));
        } else if (type == "goal_updated") {
            if (auto goal = goal_from_json(obj_at(e, "goal")))
                push_event(EventKind::Goal, "", goal_line(*goal));
        } else if (type == "artifact_created" ||
                   type == "artifact_version_added") {
            note_artifact_version(known_artifacts, e);
        } else if (type == "artifact_shown") {
            if (str_or(e, "audience", "") != "to_client") continue;
            ArtifactRef ref;
            ref.id = str_or(e, "artifact_id", "");
            ref.version = str_or(e, "version_id", "");
            if (ref.id.empty()) continue;
            std::string title;
            if (auto k = known_artifacts.find(ref.id); k != known_artifacts.end()) {
                title = k->second.title;
                if (auto v = k->second.versions.find(ref.version);
                    v != k->second.versions.end()) {
                    ref.file = v->second.file;
                    ref.media_type = v->second.media_type;
                    ref.size_bytes = v->second.size_bytes;
                    ref.file_count = v->second.file_count;
                }
            }
            if (title.empty()) title = ref.file;
            if (title.empty()) title = ref.id;
            ref.shown_seq = seq;
            Message& m = push_event(EventKind::Artifact, std::move(title),
                                    artifact_row_text(ref));
            m.artifact_mut() = std::move(ref);
        } else if (type == "artifact_hidden") {
            if (str_or(e, "audience", "") != "to_client") continue;
            const std::string hidden = str_or(e, "artifact_id", "");
            if (hidden.empty()) continue;
            for (Message& m : out)
                if (m.kind == EventKind::Artifact && m.artifact().id == hidden &&
                    m.artifact().shown_seq <= seq)
                    m.artifact_mut().hidden = true;
        } else if (type == "run_started") {
            last_run_started = seq;
            first_row_of_run[seq] = out.size();
        } else if (type == "tool_run_requested") {
            if (last_run_started != 0 && last_run_started < seq &&
                declared_calls.find(last_run_started) == declared_calls.end()) {
                int n = 0;
                if (e.contains("calls") && e.at("calls").is_array())
                    for (const json& c : e.at("calls"))
                        if (c.is_object() && !str_or(c, "tool", "").empty()) ++n;
                if (n > 0) declared_calls[last_run_started] = n;
            }
        } else if (type == "run_finished") {
            const int64_t run = int_or(e, "run", 0);
            const auto d = declared_calls.find(run);
            const int declared = d == declared_calls.end() ? 0 : d->second;
            const auto k = dispatched_calls.find(run);
            const int dispatched = k == dispatched_calls.end() ? 0 : k->second;
            const std::string note = undispatched_declared_calls_note(declared, dispatched);
            std::string outcome = str_or(obj_at(e, "outcome"), "outcome", "");
            if (outcome.empty()) outcome = "completed";
            else if (outcome != "completed" && outcome != "failed" &&
                     outcome != "cancelled" && outcome != "canceled" &&
                     outcome != "interrupted" && outcome != "error")
                wire::note_drift("run_outcome", outcome);
            Message* carrier = nullptr;
            if (const auto first = first_row_of_run.find(run); first != first_row_of_run.end())
                for (size_t i = out.size(); i > first->second; --i)
                    if (carries_run_terminal(out[i - 1])) {
                        carrier = &out[i - 1];
                        break;
                    }
            if (carrier != nullptr) {
                carrier->run_outcome = outcome;
                carrier->run_note = note;
            } else if (!note.empty() || outcome != "completed") {
                Message& m = push_event(EventKind::RunOutcome, "", "");
                m.id = "run_finished:" + std::to_string(run);
                m.run_outcome = outcome;
                m.run_note = note;
            }
            first_row_of_run.erase(run);
        } else if (type == "fork_boundary") {
            // The tag alone. The vocabulary in this repo proves the event
            // and its place at a forked journal's genesis; no file here
            // documents a payload field, so reading one would be a guess
            // and carrying it would put an unproven source identity on
            // screen and on the clipboard. Frame order is the position.
            push_event(EventKind::ForkBoundary, "", "");
        } else if (type == "compacted") {
            // The marker stays where it stood; the summary is the row's text
            // and the renderer keeps it behind a disclosure. An empty summary
            // still draws the divider -- the fact that earlier messages were
            // folded is the information, the text is the detail.
            push_event(EventKind::Compaction, "", str_or(e, "summary", ""));
        } else if (type == "element_emitted") {
            ElementFacts facts;
            if (element_facts_from_value(obj_at(e, "element"), &facts))
                elements::fold_element(out, facts, static_cast<std::uint64_t>(seq),
                                       created);
            else
                push_event(EventKind::Unsupported, sanitized_wire_tag(type), "");
        } else if (is_unsupported_wire_event(type)) {
            wire::note_drift("undecided_event", type);
            push_event(EventKind::Unsupported, sanitized_wire_tag(type), "");
        } else if (!is_silent_wire_event(type)) {
            // Ahead of the contract this build was refreshed from. One row,
            // because the server said something, and one line, because
            // nobody has ruled on it.
            wire::note_drift("event_type", type);
            push_event(EventKind::Unsupported, sanitized_wire_tag(type), "");
        }
    }
    if (!dropped_inputs.empty())
        std::erase_if(out, [&](const Message& m) {
            return m.role == Role::User && dropped_inputs.count(std::strtoll(m.id.c_str(), nullptr, 10)) != 0;
        });
    return out;
}

std::string sanitized_wire_tag(const std::string& raw) {
    std::string tag;
    tag.reserve(std::min(raw.size(), kWireTagMaxBytes + 1));
    bool pendingSpace = false;
    for (unsigned char c : raw) {
        if (c <= 0x20 || c == 0x7f) {
            pendingSpace = !tag.empty();
            continue;
        }
        if (pendingSpace) {
            tag.push_back(' ');
            pendingSpace = false;
        }
        tag.push_back(static_cast<char>(c));
    }
    while (!tag.empty() && tag.back() == ' ') tag.pop_back();
    if (tag.empty()) return kUntypedWireTag;
    if (tag.size() <= kWireTagMaxBytes) return tag;
    std::size_t cut = kWireTagMaxBytes - 3;
    while (cut > 0 && (static_cast<unsigned char>(tag[cut]) & 0xc0U) == 0x80U)
        --cut;
    tag.resize(cut);
    tag += "\xe2\x80\xa6";
    return tag;
}

void install_paged_transcript(const std::string& page_json, Session& out) {
    out.messages = parse_page_frames(page_json);
    out.dropped_inputs.clear();
    const json msg = json::parse(page_json, nullptr, false);
    if (msg.is_discarded() || !msg.contains("frames") || !msg["frames"].is_array()) return;
    for (const json& f : msg["frames"]) {
        const json& e = obj_at(f, "event");
        if (str_or(e, "type", "") == "queued_input_dropped" && int_or(e, "input", 0) > 0)
            out.dropped_inputs.push_back(static_cast<std::uint64_t>(int_or(e, "input", 0)));
    }
}

// hello.state.queue, joined to the journal rows just paged. The snapshot
// knows which inputs the server still holds and carries an 80 character
// preview of each; the user_input row knows the whole message. Neither
// alone is a queue a person can edit, and a queued row left in the
// transcript as well would read as already delivered.
void parse_queue(const std::string& hello_json, Session& out) {
    const json hello = json::parse(hello_json, nullptr, false);
    out.queue.clear();
    out.queue_known = false;
    if (hello.is_discarded()) return;
    const json& state = obj_at(hello, "state");
    if (!state.contains("queue") || !state.at("queue").is_array()) return;
    out.queue_known = true;
    for (const json& q : state.at("queue")) {
        if (!q.is_object() || int_or(q, "input", 0) <= 0) continue;
        QueuedInput row;
        row.input = static_cast<std::uint64_t>(int_or(q, "input", 0));
        // body_preview strips a channel preamble for reading; preview is
        // the raw window, and only the journal row may seed an edit.
        row.text = str_or(q, "body_preview", str_or(q, "preview", ""));
        const std::string apply = str_or(q, "apply", "");
        row.apply = apply_from_wire(apply);
        if (row.apply == Apply::Unknown) wire::note_drift("queued_apply", apply);
        row.machine_staged = q.contains("machine_staged") && q.at("machine_staged").is_boolean()
                                 ? q.at("machine_staged").get<bool>() : false;
        const json& who = obj_at(q, "principal");
        const std::string type = str_or(who, "id_type", "");
        const std::string data = str_or(who, "id_data", str_or(who, "unix", ""));
        if (!data.empty()) {
            row.principal = type.empty() ? data : type + ":" + data;
            if (type == "PERSON_ID") row.author_id = data;
            if (type == "USER") row.author_name = data;
        }
        if (q.contains("files") && q.at("files").is_array())
            for (const json& f : q.at("files")) {
                Attachment a;
                a.file_id = str_or(f, "file_id", "");
                a.name = str_or(f, "name", "attachment");
                a.media_type = str_or(f, "media_type", "application/octet-stream");
                if (!a.file_id.empty()) row.files.push_back(std::move(a));
            }
        // A machine wake is not a person's follow-up. It keeps its
        // delivery row in the transcript and gets no composer card.
        if (row.machine_staged) continue;
        out.queue.push_back(std::move(row));
    }
    for (QueuedInput& row : out.queue)
        for (const Message& m : out.messages)
            if (m.role == Role::User && m.id == std::to_string(row.input)) {
                row.text = m.text;
                row.full_text = true;
                if (row.files.empty()) row.files = m.attachments;
                if (!m.author_id.empty()) row.author_id = m.author_id;
                if (!m.author_name.empty()) row.author_name = m.author_name;
                break;
            }
    std::erase_if(out.messages, [&](const Message& m) {
        if (m.role != Role::User) return false;
        for (const QueuedInput& row : out.queue)
            if (m.id == std::to_string(row.input)) return true;
        return false;
    });
}

std::vector<SkillCatalogEntry> parse_skill_catalog(const std::string& msg_json) {
    std::vector<SkillCatalogEntry> out;
    const json msg = json::parse(msg_json, nullptr, false);
    if (msg.is_discarded() || !msg.contains("skills") || !msg["skills"].is_array()) return out;
    for (const json& e : msg["skills"]) {
        SkillCatalogEntry row{str_or(e, "kind", ""), str_or(e, "name", ""),
                              str_or(e, "description", ""), str_or(e, "argument_hint", "")};
        // A kind this build doesn't know gets no row, rather than a skill
        // row that might invoke something else entirely.
        if ((row.kind == "skill" || row.kind == "command") && !row.name.empty())
            out.push_back(std::move(row));
    }
    return out;
}

std::string queue_op_command_json(QueueOpKind op, std::uint64_t input,
                                  const std::string& text) {
    json p = {{"cmd", op == QueueOpKind::Deliver ? "deliver_queued"
                      : op == QueueOpKind::Remove ? "remove_queued" : "edit_queued"},
              {"input", input}};
    if (op == QueueOpKind::Edit) p["text"] = text;
    return p.dump();
}

}  // namespace journal

namespace journal {

std::string delta_from_accumulated(const std::string& emitted,
                                   const std::string& accumulated) {
    // Live text arrives ACCUMULATED and is installed whole. StreamSink wants
    // increments, so emit only the tail that extends what the sink already
    // has. A payload that is not an extension means a NEW block started (or
    // the text was rewritten), so it is emitted in full rather than diffed --
    // silently emitting a suffix of unrelated text would corrupt the bubble.
    if (accumulated.size() > emitted.size() &&
        accumulated.compare(0, emitted.size(), emitted) == 0)
        return accumulated.substr(emitted.size());
    if (accumulated == emitted) return "";
    return accumulated;
}

// The classifier proper, over an ALREADY-PARSED frame.
//
// The websocket receive loop parses every frame into a json object to read its
// "type", and then used to call classify_live_frame(msg.dump()) -- serialising
// that object back to text so this function could parse it a second time.
// Every frame on the wire was parse -> dump -> parse, at token rate.
//
// MEASURED, 5000 frames, CLOCK_THREAD_CPUTIME_ID:
//   dump() + re-parse            11.6 ms   (2.3 us/frame)
//   read the parsed object        0.096 ms (0.02 us/frame)   -- 121x cheaper
//
// Published (journal_client.h) so the path production actually takes is the
// path a test can drive; .cpp-private would have left the hot path untested.
LiveFrame classify_live_frame_parsed(const json& root, LiveBlocks& blocks) {
    LiveFrame lf;
    if (root.is_discarded() || !root.is_object()) return lf;
    // A retract says a live partial is gone; there is nothing to show for it
    // -- except the compaction lane, where "gone" is the only word a
    // cancelled or failed round ever says (a finished one promotes into the
    // durable `compacted` instead).
    const std::string frame = str_or(root, "frame", "");
    if (frame == "retract") {
        const json& key = obj_at(root, "key");
        if (key.is_object() && key.contains("Compaction"))
            lf.kind = LiveFrame::Kind::CompactionRetracted;
        return lf;
    }

    const json& e = obj_at(root, "event");
    const std::string type = str_or(e, "type", "");

    if (type == "model_call_started") {
        // Block indices are per model call and restart at 0, so a stale map
        // would attribute the next call's reply to the last call's reasoning.
        blocks.clear();
        return lf;
    }
    if (type == "block_delta") {
        // The live increment. `delta` is a tagged union: "start" opens a block,
        // "append" carries new text. Anything else is a shape this build does
        // not know and must not guess at.
        const int index = static_cast<int>(int_or(e, "index", -1));
        const json& d = obj_at(e, "delta");
        const std::string which = str_or(d, "delta", "");
        if (which == "start") {
            const std::string kind = str_or(obj_at(d, "kind"), "kind", "");
            blocks.note(index, kind);
            lf.kind = LiveFrame::Kind::BlockStart;
            lf.payload = kind;
        } else if (which == "append") {
            const std::string kind = blocks.kind_at(index);
            lf.payload = str_or(d, "text", "");
            if (kind == "thinking") {
                lf.kind = LiveFrame::Kind::ThinkingAppend;
            } else if (kind == "tool_use" || kind == "redacted_thinking") {
                // The JSON argument object of a call, arriving a few
                // characters at a time. It is the tool row's content, not the
                // reply's, and the tool row is built from tool_intent.
                lf.kind = LiveFrame::Kind::ToolInputAppend;
                lf.payload.clear();
            } else if (kind.empty() || kind == "text") {
                // Empty means this socket never saw the start, and the reply
                // is still the only safe reading of an unattributed append.
                lf.kind = LiveFrame::Kind::TextAppend;
            } else {
                // A kind this build predates used to fall in with the reply,
                // splicing whatever it carries into the assistant's words.
                wire::note_drift("block_kind", kind);
                lf.payload.clear();
            }
        }
        return lf;
    }
    if (type == "block") {
        const json& b = obj_at(e, "block");
        const std::string kind = str_or(b, "kind", "");
        blocks.note(static_cast<int>(int_or(e, "index", -1)), kind);
        if (kind == "text") {
            lf.kind = LiveFrame::Kind::Text;
            lf.payload = str_or(b, "text", "");
        } else if (kind == "thinking") {
            lf.kind = LiveFrame::Kind::Thinking;
            lf.payload = str_or(b, "text", "");
        }
        // tool_use is the announcement of a call that tool_intent then makes;
        // showing both would double the affordance, same as in the history fold.
        return lf;
    }
    if (type == "tool_intent") {
        lf.kind = LiveFrame::Kind::ToolCall;
        lf.payload = str_or(e, "tool", "");
        return lf;
    }
    if (type == "session_renamed") {
        lf.kind = LiveFrame::Kind::Title;
        lf.payload = str_or(e, "title", "");
        return lf;
    }
    if (type == "run_finished") {
        lf.kind = LiveFrame::Kind::Finished;
        return lf;
    }
    if (type == "compaction_started") {
        // Re-staged on the same key each time the summarizer reports usage;
        // the anchor rides every re-stage, the usage only once it exists.
        // Missing fields are LEFT OUT of the payload rather than zeroed, so
        // the consumer can tell "no reading yet" from "0 tokens".
        json p = json::object();
        if (const int64_t at = int_or(e, "started_at_unix_ms", 0); at > 0)
            p["started_at_unix_ms"] = at;
        const json& usage = obj_at(e, "usage");
        if (usage.is_object() && usage.contains("output"))
            p["output_tokens"] = int_or(usage, "output", 0);
        lf.kind = LiveFrame::Kind::Compacting;
        lf.payload = p.dump();
        return lf;
    }
    if (type == "compact_requested") {
        // The QUEUED receipt (spec 314): the request now sits in the
        // session's pending slot until a boundary takes it up. A LIVE frame
        // only: on a page fetch the pair stays silent (a queued request is
        // not a transcript row; the reference draws none).
        json p = json::object();
        p["apply"] = str_or(e, "apply", "after_tool_round");
        p["idempotency_key"] = str_or(e, "idempotency_key", "");
        if (const int64_t seq = int_or(root, "seq", 0); seq > 0) p["seq"] = seq;
        lf.kind = LiveFrame::Kind::CompactRequested;
        lf.payload = p.dump();
        return lf;
    }
    if (type == "compact_applied") {
        json p = json::object();
        p["request"] = int_or(e, "request", 0);
        lf.kind = LiveFrame::Kind::CompactApplied;
        lf.payload = p.dump();
        return lf;
    }
    if (type == "compacted") {
        // The marker is a durable row with a seq, and the seq is the id the
        // page parser gives every row (push_event), so the row the drain
        // lands under this id is the row a later refetch finds and refreshes
        // in place -- without it reconcile_transcript appends the server's
        // copy at the tail and the divider stands twice.
        json p = json::object();
        if (const int64_t seq = int_or(root, "seq", 0); seq > 0)
            p["id"] = std::to_string(seq);
        p["summary"] = str_or(e, "summary", "");
        lf.kind = LiveFrame::Kind::Compacted;
        lf.payload = p.dump();
        return lf;
    }
    if (type == "elicitation_requested") {
        lf.kind = LiveFrame::Kind::AskRaised;
        return lf;
    }
    if (type == "model_call_fallback") {
        lf.kind = LiveFrame::Kind::ModelFallback;
        lf.payload = str_or(e, "to", "");
        return lf;
    }
    if (type == "options_changed") {
        lf.kind = LiveFrame::Kind::ModelPinned;
        lf.payload = llm_model_of(obj_at(e, "options"));
        return lf;
    }
    if (type == "elicitation_resolved" || type == "child_elicitation_update" ||
        type == "child_elicitation_notice") {
        lf.kind = LiveFrame::Kind::AskSettled;
        return lf;
    }
    return lf;
}

void LiveBlocks::note(int index, std::string kind) {
    if (index < 0 || kind.empty()) return;
    kind_[index] = std::move(kind);
}

void LiveBlocks::clear() { kind_.clear(); }

std::string LiveBlocks::kind_at(int index) const {
    auto it = kind_.find(index);
    return it == kind_.end() ? std::string() : it->second;
}

bool LiveTurn::feed(const json& msg, const StreamSink& sink) {
    if (final_.created_at == 0) {
        final_.role = Role::Assistant;
        final_.created_at = static_cast<int64_t>(std::time(nullptr));
    }
    if (str_or(msg, "type", "") != "frame") return true;

    if (str_or(msg, "frame", "") == "durable" && int_or(msg, "seq", 0) > boundary_) {
        const std::string t = str_or(obj_at(msg, "event"), "type", "");
        if (t == "session_halted")
            sink.emit_event({StreamEventKind::HaltChanged, "halted"});
        else if (t == "session_resumed")
            sink.emit_event({StreamEventKind::HaltChanged, "resumed"});
        else if (t == "control_mode_changed") {
            // No transcript row: the mark is state. It still has to leave
            // this turn, because a switch the loader never heard about is a
            // sensitive body in search until the next refetch.
            const std::string payload =
                control_modes_payload(obj_at(msg, "event"), "to");
            if (!payload.empty())
                sink.emit_event({StreamEventKind::ControlModesChanged, payload});
        }
    }

    const LiveFrame lf = classify_live_frame_parsed(msg, blocks_);
    switch (lf.kind) {
        case LiveFrame::Kind::BlockStart:
            // A fresh block: the per-block buffer restarts, but the assembled
            // reply keeps everything before it.
            emitted_.clear();
            break;
        case LiveFrame::Kind::TextAppend:
            if (!lf.payload.empty()) {
                sink.emit_delta(lf.payload);
                final_.text += lf.payload;
                emitted_ += lf.payload;
            }
            break;
        case LiveFrame::Kind::Text: {
            // The payload is the ACCUMULATED text at this key, installed
            // whole -- so emit only the part the sink has not seen. A
            // shorter payload means a different block started, not a
            // rewind, so start the diff over from there.
            // The whole block: either the settled durable copy of what we
            // just streamed (diff is empty -- do NOT print it twice), or a
            // partial handed to us by attaching mid-turn (diff is the lot).
            const std::string d = delta_from_accumulated(emitted_, lf.payload);
            if (!d.empty()) {
                sink.emit_delta(d);
                final_.text += d;
            }
            emitted_ = lf.payload;
            break;
        }
        case LiveFrame::Kind::ThinkingAppend:
        case LiveFrame::Kind::Thinking:
            sink.emit_event({StreamEventKind::Thinking, lf.payload});
            break;
        case LiveFrame::Kind::ToolCall:
            sink.emit_event({StreamEventKind::ToolCall, lf.payload});
            break;
        case LiveFrame::Kind::Title:
            sink.emit_event({StreamEventKind::TitleUpdate, lf.payload});
            break;
        case LiveFrame::Kind::ModelFallback:
            if (!lf.payload.empty())
                sink.emit_event({StreamEventKind::ModelFallback, lf.payload});
            break;
        case LiveFrame::Kind::ModelPinned:
            sink.emit_event({StreamEventKind::ModelPinned, lf.payload});
            break;
        case LiveFrame::Kind::Compacting:
            sink.emit_event({StreamEventKind::Compacting, lf.payload});
            break;
        case LiveFrame::Kind::Compacted:
            sink.emit_event({StreamEventKind::Compacted, lf.payload});
            break;
        case LiveFrame::Kind::CompactionRetracted:
            sink.emit_event({StreamEventKind::CompactionRetracted, ""});
            break;
        case LiveFrame::Kind::CompactRequested:
            sink.emit_event({StreamEventKind::CompactRequested, lf.payload});
            break;
        case LiveFrame::Kind::CompactApplied:
            sink.emit_event({StreamEventKind::CompactApplied, lf.payload});
            break;
        case LiveFrame::Kind::Finished:
            return false;
        case LiveFrame::Kind::AskRaised: {
            json entry;
            if (elicitation::ask_entry_from_frame(msg.dump(), &entry)) {
                upsert_ask(std::move(entry));
                emit_asks(sink);
            }
            return false;
        }
        case LiveFrame::Kind::AskSettled:
            if (drop_settled_ask(msg.dump()) || fold_child_update(msg.dump()))
                emit_asks(sink);
            break;
        case LiveFrame::Kind::ToolInputAppend:
        case LiveFrame::Kind::Ignore:
            break;
    }
    return true;
}

void LiveTurn::seed_asks(const json& state, const StreamSink& sink) {
    asks_.clear();
    children_ = json::array();
    if (causesShared_ == nullptr) childCause_.clear();
    if (state.is_object() && state.contains("pending_elicitations") &&
        state.at("pending_elicitations").is_array())
        for (const json& e : state.at("pending_elicitations"))
            if (e.is_object()) asks_.push_back(e);
    if (state.is_object() && state.contains("child_pending_elicitations") &&
        state.at("child_pending_elicitations").is_array())
        children_ = state.at("child_pending_elicitations");
    asksKnown_ = true;
    emit_asks(sink);
}

void LiveTurn::upsert_ask(json entry) {
    // The two reads below are the last .value() calls on this path, and
    // asks_ is fed straight from the server's own pending_elicitations rows
    // (seed_asks checks only is_object). A row with "elicitation": null makes
    // .value() throw type_error.302 -- it falls back for an ABSENT key, never
    // for a present null -- and nothing on the turn loop catches, so it is a
    // terminate. int_or is what every other reader in this file uses.
    const int64_t seq = int_or(entry, "elicitation", -1);
    for (json& held : asks_)
        if (int_or(held, "elicitation", -1) == seq) {
            held = std::move(entry);
            return;
        }
    asks_.push_back(std::move(entry));
}

bool LiveTurn::drop_settled_ask(const std::string& frame_json) {
    std::uint64_t seq = 0;
    std::string action;
    std::string by;
    if (!elicitation::fold_ask_resolved(frame_json, &seq, &action, &by))
        return false;
    const std::size_t before = asks_.size();
    std::vector<json> kept;
    for (const json& e : asks_) {
        const bool same =
            e.is_object() && e.contains("elicitation") &&
            e.at("elicitation").is_number_integer() &&
            static_cast<std::uint64_t>(e.at("elicitation").get<int64_t>()) ==
                seq;
        if (!same) kept.push_back(e);
    }
    asks_ = std::move(kept);
    return asks_.size() != before;
}

static const json* detail_child_entry(const json& row) {
    if (!row.is_object()) return nullptr;
    const auto it = row.find("elicitation");
    if (it == row.end() || !it->is_object()) return nullptr;
    return &*it;
}

bool LiveTurn::fold_child_update(const std::string& frame_json) {
    std::string session;
    std::uint64_t seq = 0;
    std::uint64_t cause = 0;
    bool pending = false;
    json entry;
    bool causeKnown = false;
    if (!elicitation::fold_child_update(frame_json, &session, &seq, &cause,
                                        &causeKnown, &pending, &entry))
        return false;
    if (!causeKnown) return false;

    ChildCauseMap& causes =
        causesShared_ != nullptr ? *causesShared_ : childCause_;
    const auto key = std::make_pair(session, seq);
    const auto seen = causes.find(key);
    if (seen != causes.end() && cause <= seen->second) return false;
    causes[key] = cause;
    json kept = json::array();
    bool changed = false;
    for (const json& row : children_) {
        const json* held = detail_child_entry(row);
        const bool same =
            elicitation::detail::str_field(row, "session") == session &&
            held != nullptr &&
            static_cast<std::uint64_t>(elicitation::detail::int_field(
                *held, "elicitation", 0)) == seq;
        if (same) {
            changed = true;
            continue;
        }
        kept.push_back(row);
    }
    if (pending) {
        kept.push_back({{"session", session}, {"elicitation", entry}});
        changed = true;
    }
    children_ = std::move(kept);
    return changed;
}

void LiveTurn::emit_asks(const StreamSink& sink) const {
    if (!asksKnown_) return;
    json own = json::array();
    for (const json& e : asks_) own.push_back(e);
    const json state = {{"pending_elicitations", own},
                        {"child_pending_elicitations", children_}};
    sink.emit_event({StreamEventKind::AsksChanged, state.dump()});
}

// The stateless form, kept for callers that classify one frame in isolation.
// It cannot attribute an append to a block, so it calls every increment text.
LiveFrame classify_live_frame_parsed(const json& root) {
    LiveBlocks scratch;
    return classify_live_frame_parsed(root, scratch);
}

// The published entry point: parse, then classify. Unchanged contract — never
// throws, anything unrecognised is Ignore. tests/unit/test_journal.cpp
// drives the classifier through this overload.
LiveFrame classify_live_frame(const std::string& msg_json) {
    return classify_live_frame_parsed(json::parse(msg_json, nullptr, false));
}

bool fold_session_renamed(const std::string& msg_json, SessionSummary& summary) {
    json root = json::parse(msg_json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return false;
    const json& e = obj_at(root, "event");
    if (str_or(e, "type", "") != "session_renamed") return false;
    const std::string title = str_or(e, "title", "");
    if (title.empty()) return false;
    summary.title = title;
    return true;
}

}  // namespace journal

bool JournalClient::read_pending_asks(const std::string& id,
                                         std::vector<PendingAsk>* out) {
    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return false;

    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return false;
    struct Closer {
        ws_conn* c;
        ~Closer() { ws_close(c); }
    } closer{conn};

    const json attach = {{"cmd", "attach"},
                         {"session_id", id},
                         {"auth", credential_auth(cfg, token.value)}};
    const json env = {{"sub", 1}, {"payload", attach}};
    const std::string wire = env.dump();
    if (!send_wire(conn, q, wire)) return false;

    const json hello = q.wait_for_type("hello", kProbeHelloTimeoutSecs);
    if (hello.is_discarded()) return false;
    if (str_or(hello, "type", "") != "hello") return false;
    if (out != nullptr)
        *out = elicitation::asks_from_state(obj_at(hello, "state"), id);
    return true;
}

void JournalClient::forget_child_questions(
    const std::vector<PendingAsk>& live) {
    std::set<std::pair<std::string, std::uint64_t>> keep;
    std::set<std::string> kids;
    for (const PendingAsk& a : live)
        if (!a.child_session.empty()) {
            keep.insert(std::make_pair(a.child_session, a.seq));
            kids.insert(a.child_session);
        }
    std::lock_guard<std::mutex> lk(childQuestionsMu_);
    for (auto it = childQuestions_.begin(); it != childQuestions_.end();)
        it = keep.count(it->first) == 0 ? childQuestions_.erase(it)
                                        : std::next(it);
    for (auto it = childProbeFailed_.begin(); it != childProbeFailed_.end();)
        it = kids.count(it->first) == 0 ? childProbeFailed_.erase(it)
                                        : std::next(it);
}

void JournalClient::resolve_child_questions(
    std::vector<PendingAsk>& asks) {
    std::set<std::string> kids;
    {
        std::lock_guard<std::mutex> lk(childQuestionsMu_);
        for (PendingAsk& a : asks) {
            if (a.child_session.empty() || !a.has_file_question()) continue;
            const auto key = std::make_pair(a.child_session, a.seq);
            const auto hit = childQuestions_.find(key);
            if (hit != childQuestions_.end()) {
                a.questions = hit->second;
                continue;
            }
            const auto failed = childProbeFailed_.find(a.child_session);
            if (failed != childProbeFailed_.end()) {
                if (std::chrono::steady_clock::now() - failed->second <
                    child_probe_retry()) {
                    a.child_keys_unknown = true;
                    continue;
                }
                childProbeFailed_.erase(failed);
            }
            kids.insert(a.child_session);
        }
    }
    if (kids.empty()) return;

    constexpr std::size_t kMaxProbesAtOnce = 4;
    const auto probeDeadline = std::chrono::steady_clock::now() +
                               std::chrono::seconds(kChildProbeBudgetSecs);
    std::vector<std::string> ids(kids.begin(), kids.end());
    std::vector<std::pair<bool, std::vector<PendingAsk>>> results(ids.size());
    for (std::size_t base = 0; base < ids.size(); base += kMaxProbesAtOnce) {
        if (std::chrono::steady_clock::now() +
                std::chrono::seconds(kProbeHelloTimeoutSecs) >
            probeDeadline)
            break;
        const std::size_t end =
            std::min(base + kMaxProbesAtOnce, ids.size());
        std::vector<std::future<std::pair<bool, std::vector<PendingAsk>>>> run;
        run.reserve(end - base);
        for (std::size_t i = base; i < end; ++i) {
            const std::string kid = ids[i];
            run.push_back(std::async(std::launch::async, [this, kid] {
                std::vector<PendingAsk> live;
                const bool ok = read_pending_asks(kid, &live);
                return std::make_pair(ok, live);
            }));
        }
        for (std::size_t i = base; i < end; ++i)
            results[i] = run[i - base].get();
    }

    for (std::size_t i = 0; i < results.size(); ++i) {
        auto got = results[i];
        for (PendingAsk& a : asks) {
            if (a.child_session != ids[i]) continue;
            if (!got.first) {
                a.child_keys_unknown = true;
                std::lock_guard<std::mutex> lk(childQuestionsMu_);
                childProbeFailed_[a.child_session] =
                    std::chrono::steady_clock::now();
                continue;
            }
            bool matched = false;
            for (const PendingAsk& real : got.second)
                if (real.seq == a.seq) {
                    a.questions = real.questions;
                    matched = true;
                    std::lock_guard<std::mutex> lk(childQuestionsMu_);
                    childQuestions_[std::make_pair(a.child_session, a.seq)] =
                        real.questions;
                    break;
                }
            if (!matched) a.child_keys_unknown = true;
        }
    }
}

// A session's creation time is the wall-clock stamp on its FIRST journal row
// (seq 1, SessionCreated): `list` rows carry no creation time, and every
// durable frame carries `created_at_unix_ms`. So: attach, ask for one frame
// below seq 2, read its stamp. One attach per session, asked once -- the
// caller keeps the answer, since a creation time never changes.
Result<int64_t> JournalClient::session_created_at(const std::string& id) {
    const auto fail = [](const std::string& why) {
        return Result<int64_t>::failure(why);
    };
    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);

    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return fail("could not parse " + url);
    struct Closer {
        ws_conn* c;
        ~Closer() { ws_close(c); }
    } closer{conn};

    const json attach_env = {
        {"sub", 1},
        {"payload",
         {{"cmd", "attach"},
          {"session_id", id},
          {"auth", credential_auth(cfg, token.value)}}}};
    const std::string attach_wire = attach_env.dump();
    if (!send_wire(conn, q, attach_wire))
        return fail("socket closed before attach was sent");
    const json hello = q.wait_for_type("hello", kReplyTimeoutSecs);
    if (hello.is_discarded()) {
        auth_.invalidate();
        return fail("no hello for " + id + " (" + q.why_closed() + ")");
    }
    if (str_or(hello, "type", "") == "error")
        return fail("attach refused: " + str_or(hello, "message", "(no message)"));

    const json page_env = {
        {"sub", 1},
        {"payload", {{"cmd", "page"}, {"before", 2}, {"limit", 1}}}};
    const std::string page_wire = page_env.dump();
    if (!send_wire(conn, q, page_wire))
        return fail("socket closed before page was sent");
    const json page = q.wait_for_type("page", kReplyTimeoutSecs);
    if (page.is_discarded())
        return fail("no page for " + id + " (" + q.why_closed() + ")");
    if (str_or(page, "type", "") == "error")
        return fail("page refused: " + str_or(page, "message", "(no message)"));
    if (!page.contains("frames") || !page["frames"].is_array() ||
        page["frames"].empty())
        return fail("no first row for " + id);
    const json& first = page["frames"].front();
    // Only the session's own first row says when it was created; a journal
    // whose seq 1 is gone answers nothing rather than a later row's time.
    if (int_or(first, "seq", 0) != 1)
        return fail("first row of " + id + " is not seq 1");
    const int64_t ms = int_or(first, "created_at_unix_ms", 0);
    if (ms <= 0) return fail("first row of " + id + " carries no time");
    return Result<int64_t>::success(ms / 1000);
}

std::string JournalClient::attach_and_page(const std::string& id, int limit,
                                              Session* out, std::string* error,
                                              bool* refused,
                                              std::uint64_t since_seq) {
    const auto fail = [&](const std::string& why) {
        if (error != nullptr) *error = why;
        return std::string();
    };
    if (refused != nullptr) *refused = false;

    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);

    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return fail("could not parse " + url);

    struct Closer {
        ws_conn* c;
        ~Closer() { ws_close(c); }
    } closer{conn};

    // sub 1 is the session channel; attach must carry the credential.
    json attach = {{"cmd", "attach"},
                   {"session_id", id},
                   {"auth", credential_auth(cfg, token.value)}};
    const json attach_env = {{"sub", 1}, {"payload", attach}};
    const std::string attach_wire = attach_env.dump();
    if (!send_wire(conn, q, attach_wire))
        return fail("socket closed before attach was sent");

    const json hello = q.wait_for_type("hello", kReplyTimeoutSecs);
    if (hello.is_discarded()) {
        auth_.invalidate();
        return fail("no hello for " + id + " (" + q.why_closed() + ")");
    }
    if (str_or(hello, "type", "") == "error") {
        auth_.invalidate();
        if (refused != nullptr) *refused = true;
        return fail("attach refused: " + str_or(hello, "message", "(no message)"));
    }

    // One capabilities parse for this attach. The greeting's own list and
    // the connection hello's stay apart on the session, and every parser
    // below reads them from there rather than re-reading the hello.
    {
        const wire::Capabilities caps = wire::capabilities_from(hello);
        out->capabilities_advertised = caps.advertised;
        out->capabilities.assign(caps.tokens.begin(), caps.tokens.end());
        std::sort(out->capabilities.begin(), out->capabilities.end());
        out->connection_capabilities = q.connection_capabilities;
    }
    // hello.state carries what the session list could not: a real title, and
    // the token accounting behind a context meter.
    const json& state = obj_at(hello, "state");
    const std::string title = str_or(state, "title", "");
    // Adopt the server's title unless it is the create-time placeholder a
    // human never typed: that placeholder would bury the subject the list
    // row already resolved (iss-xxxx; ThreadTitle.named's second rung).
    if (!title.empty() &&
        (out->summary.title_is_human ||
         !api::create_title::is_placeholder(title)))
        out->summary.title = title;
    apply_state(state, out->summary);
    out->context = context_usage_from_state(state);
    apply_brakes_from_state(state, *out);
    journal::parse_serving_model(hello.dump(), *out);
    journal::parse_pending_compaction(hello.dump(), *out);
    journal::parse_attached_nodes(hello.dump(), *out);
    journal::parse_plan_goal_state(hello.dump(), *out);
    journal::parse_pending_asks(hello.dump(), *out);
    resolve_child_questions(out->pending_asks);
    forget_child_questions(out->pending_asks);

    // Page BACKWARD from the newest until the server says done.
    //
    // limit == 0 means "the whole transcript" to this app (loader_system's
    // load-older path). It is NOT a wire value: clamping it into 1..500 like a
    // real limit would ask for a single frame and hand back a one-message
    // transcript, which is how this first went wrong.
    const bool want_all = (limit <= 0);
    // A resume pages until it reaches the seq the caller already holds, so a
    // long absence is drained whole instead of clipped to one window.
    const bool resume = !want_all && since_seq > 0;
    // A session can be millions of seqs long; "all" has to mean "all we will
    // sit here for". 20 pages of 500 is 10k frames, well past any transcript a
    // person reads, and the caller still learns there is more.
    constexpr int kMaxPages = 20;
    const int pageBound = hanabi::api::resume_paging::page_bound(want_all, resume, kMaxPages);
    // Pages arrive newest-first, oldest-first WITHIN a page. Collect them and
    // splice in ascending seq order so the fold sees one continuous history --
    // a tool_result must be able to find an intent from an earlier page.
    std::vector<json> pages;
    uint64_t before = std::numeric_limits<uint64_t>::max();
    bool done = false;
    bool serverDone = false;
    bool reached = !resume;
    const auto page_failure = [&](const std::string& why) -> std::optional<std::string> {
        const auto gap = hanabi::api::resume_paging::on_page_error(
            resume, static_cast<int>(pages.size()), before);
        if (!gap.keepPages) return fail(why);
        serverDone = false;
        return std::nullopt;
    };
    for (int p = 0; p < pageBound && !done; ++p) {
        const int per_page = hanabi::api::resume_paging::page_limit(p, limit, resume);
        const json page_env = {{"sub", 1},
                               {"payload",
                                {{"cmd", "page"},
                                 {"before", before},
                                 {"limit", per_page}}}};
        const std::string page_wire = page_env.dump();
        if (!send_wire(conn, q, page_wire)) {
            if (auto f = page_failure("socket closed before page was sent")) return *f;
            break;
        }
        const json page = q.wait_for_type("page", kReplyTimeoutSecs);
        if (page.is_discarded()) {
            if (auto f = page_failure("no page for " + id + " (" + q.why_closed() + ")")) return *f;
            break;
        }
        if (str_or(page, "type", "") == "error") {
            if (auto f = page_failure("page refused: " + str_or(page, "message", "(no message)"))) {
                // The hello may have carried the whole snapshot before
                // this no arrived. It's still the server answering about
                // the session, not transport weather, so the row and the
                // pane have to read it as a refusal.
                if (refused != nullptr) *refused = true;
                return *f;
            }
            break;
        }
        const json& frames = page.contains("frames") && page["frames"].is_array()
                                 ? page["frames"]
                                 : json::array();
        // Only the server gets to say the journal starts here. An
        // absent `done` isn't that answer, and neither is an empty
        // page on its own -- the reference reads both the same way, so
        // a filtered or bookkeeping-only tail keeps its older history
        // on offer instead of closing the conversation.
        serverDone = bool_or(page, "done", false);
        if (frames.empty()) { done = serverDone; break; }
        const uint64_t oldest =
            static_cast<uint64_t>(int_or(frames.front(), "seq", 0));
        pages.push_back(frames);
        done = serverDone;
        switch (hanabi::api::resume_paging::after_page(resume, oldest, since_seq)) {
            case hanabi::api::resume_paging::Next::Reached: reached = true; done = true; break;
            case hanabi::api::resume_paging::Next::NoCursor: done = true; break;
            // Next page ends where this one begins.
            case hanabi::api::resume_paging::Next::Continue: before = oldest; break;
        }
    }
    json all = json::array();
    for (auto it = pages.rbegin(); it != pages.rend(); ++it)
        for (const json& f : *it) all.push_back(f);
    const json combined = {{"type", "page"}, {"frames", all}};
    journal::install_paged_transcript(combined.dump(), *out);
    journal::parse_queue(hello.dump(), *out);
    out->snapshot_seq = static_cast<std::uint64_t>(std::max<int64_t>(0, int_or(hello, "boundary", 0)));
    journal::parse_element_state(hello.dump(), *out);
    // Only claim there is more when the server said so and we stopped asking.
    out->has_more_older = hanabi::api::resume_paging::has_more_older(resume, reached, serverDone, done);
    return hello.dump();
}

JournalClient::MessagePost JournalClient::post_message(
    const std::string& session_id, const OutgoingMessage& message,
    const std::string& apply, const StreamSink& sink) {
    MessagePost out;
    if (sink.cancelled()) {
        out.failure = {SendFailureKind::Cancelled, "Upload cancelled."};
        return out;
    }
    for (std::size_t i = 0; i < message.attachments.size(); ++i) {
        sink.emit_upload(UploadProgress{UploadPhase::Preparing,
                                        message.attachments[i].name, i + 1,
                                        message.attachments.size(), 0,
                                        message.attachments[i].size_bytes});
    }
    auto request = journal::message_request_json(message, apply);
    if (!request.ok) {
        out.failure = {SendFailureKind::Rejected, request.error};
        return out;
    }
    if (sink.cancelled()) {
        out.failure = {SendFailureKind::Cancelled, "Upload cancelled."};
        return out;
    }

    const auto& cfg = auth_.config();
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::string auth_error;
        const auto token = auth_.get(&auth_error);
        if (token.empty()) {
            out.failure = {SendFailureKind::Retryable, auth_error};
            return out;
        }
        std::vector<std::pair<std::string, std::string>> headers{
            {cfg.credential_header, token.value},
            {"User-Agent", journal::user_agent()}};
        if (const std::string id = journal::configured_app_id(cfg);
            !id.empty())
            headers.emplace_back(cfg.app_id_header, id);
        const std::string path = "/sessions/" + journal::percent_encode(session_id) +
                                 "/messages";
        std::size_t uploadedBytes = 0;
        std::size_t uploadBytes = request.value.size();
        const auto progress = [&](std::size_t sent, std::size_t total) {
            uploadedBytes = sent;
            uploadBytes = total;
            UploadProgress update;
            update.phase = UploadPhase::Uploading;
            update.name = message.attachments.size() == 1
                              ? message.attachments.front().name
                              : std::to_string(message.attachments.size()) + " files";
            update.file_index = message.attachments.size();
            update.file_count = message.attachments.size();
            update.sent_bytes = sent;
            update.total_bytes = total;
            sink.emit_upload(update);
            return !sink.cancelled();
        };
        // Not the library: the route can refuse this request before it
        // reads the body, and upload_post.h says what the library does
        // with a refusal that arrives while a body is still leaving.
        const auto response = upload_post::post_json(
            upload_post::Target{cfg.host, cfg.proxy_host, cfg.proxy_port},
            path, headers, request.value, progress);
        if (response.status == 0) {
            if (response.cancelled ||
                (sink.cancelled() && uploadedBytes < uploadBytes)) {
                out.failure = {SendFailureKind::Cancelled, "Upload cancelled."};
            } else if (!response.body_complete) {
                // A body that never finished leaving cannot have been
                // parsed, so this is a refusal-shaped fact rather than
                // an unknown outcome: nothing was delivered, and the
                // Rejected path hands the draft and the files back.
                out.failure = {
                    SendFailureKind::Rejected,
                    "The upload didn't go through: the connection closed "
                    "before the files finished sending, so nothing was "
                    "delivered. Your draft and files are still here."};
            } else {
                out.failure = {
                    SendFailureKind::Unknown,
                    "The upload connection ended before the server confirmed delivery. Check the transcript before retrying."};
            }
            return out;
        }
        if (response.status == 401 && attempt == 0) {
            auth_.invalidate();
            continue;
        }
        if (response.status != 202) {
            out.failure =
                journal::message_http_failure(
                    response.status, response.body,
                    wire_names::inbound_code(
                        upload_post::header_value(response,
                                                  cfg.error_code_header.c_str()),
                        vocabulary(cfg)),
                    upload_post::header_value(response,
                                              cfg.app_id_state_header.c_str()));
            return out;
        }
        auto accepted = journal::parse_message_response(response.body);
        if (!accepted.ok) {
            out.failure = {SendFailureKind::Unknown, accepted.error};
            return out;
        }
        sink.emit_upload(UploadProgress{UploadPhase::Processing,
                                        message.attachments.size() == 1
                                            ? message.attachments.front().name
                                            : std::to_string(message.attachments.size()) +
                                                  " files",
                                        message.attachments.size(),
                                        message.attachments.size(),
                                        request.value.size(), request.value.size()});
        sink.emit_accepted(accepted.value);
        out.accepted = true;
        out.input_id = accepted.value;
        return out;
    }
    out.failure = {SendFailureKind::Rejected,
                   "The server refused the refreshed credential."};
    return out;
}

void JournalClient::run_turn(const std::string& session_id,
                                const OutgoingMessage& message,
                                const std::string& apply,
                                const StreamSink& sink) {
    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    hanabi::send_diag::mark("auth");
    if (token.empty()) { sink.emit_error(auth_err); return; }

    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    hanabi::send_diag::mark("dialed");
    if (conn == nullptr) { sink.emit_error("could not parse " + url); return; }
    struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};

    const json attach_env = {
        {"sub", 1},
        {"payload",
         {{"cmd", "attach"},
          {"session_id", session_id},
          {"auth", credential_auth(cfg, token.value)}}}};
    const std::string attach_wire = attach_env.dump();
    if (!send_wire(conn, q, attach_wire)) {
        sink.emit_error("socket closed before attach was sent");
        return;
    }
    hanabi::send_diag::mark("attach-sent");
    const json hello = q.wait_for_type("hello", kReplyTimeoutSecs);
    hanabi::send_diag::mark("hello");
    if (hello.is_discarded()) {
        auth_.invalidate();
        sink.emit_error("no hello for " + session_id + " (" + q.why_closed() + ")");
        return;
    }
    if (str_or(hello, "type", "") == "error") {
        auth_.invalidate();
        sink.emit_error("attach refused: " +
                        str_or(hello, "message", "(no message)"));
        return;
    }

    if (message.attachments.empty()) {
        const json input_env = {
            {"sub", 1},
            {"payload", json::parse(journal::input_command_json(
                            message.text, apply, message.local_id,
                            wire::capabilities_from(hello).has("input_idempotency")))}};
        const std::string input_wire = input_env.dump();
        if (!send_wire(conn, q, input_wire)) {
            sink.emit_error("socket closed before input was sent");
            return;
        }
        hanabi::send_diag::mark("wire");
    } else {
        const MessagePost posted = post_message(session_id, message, apply, sink);
        if (!posted.accepted) {
            sink.emit_failure(posted.failure.kind, posted.failure.message);
            return;
        }
    }

    // There is no ack. The durable user_input frame IS the acknowledgement,
    // and the reply then arrives as live frames until run_finished.
    //
    // An agent turn can legitimately run for minutes -- tool rounds, model
    // calls -- so the wait is bounded by SILENCE, not by total duration:
    // as long as frames keep arriving we keep reading.
    journal::LiveTurn turn;
    turn.share_child_causes(&childCauses_);
    turn.set_boundary(int_or(hello, "boundary", 0));
    if (const std::string payload =
            control_modes_payload(obj_at(hello, "state"), "control_modes");
        !payload.empty())
        sink.emit_event({StreamEventKind::ControlModesChanged, payload});
    turn.seed_asks(obj_at(hello, "state"), sink);

    const auto deadline_from_now = [] {
        return std::chrono::steady_clock::now() +
               std::chrono::seconds(kTurnIdleTimeoutSecs);
    };
    auto idle_deadline = deadline_from_now();

    for (;;) {
        const json msg = q.wait_for_next(idle_deadline);
        if (msg.is_discarded()) {
            if (q.is_closed()) {
                if (turn.assembled().text.empty()) {
                    sink.emit_error("connection closed mid-turn: " +
                                    q.why_closed());
                    return;
                }
                break;
            }
            // Silence for the whole idle window. Hand back what did arrive
            // rather than throwing the turn away -- a partial reply the user
            // can read beats an error that discards it.
            break;
        }
        idle_deadline = deadline_from_now();

        if (str_or(msg, "type", "") == "error") {
            sink.emit_error("server error: " +
                            str_or(msg, "message", "(no message)"));
            return;
        }
        if (!turn.feed(msg, sink)) {
            sink.emit_done(turn.assembled());
            return;
        }
    }
    sink.emit_done(turn.assembled());
}

void JournalClient::send_message_streaming(const std::string& session_id,
                                               const std::string& prompt,
                                               const StreamSink& sink) {
    send_message_streaming(session_id, attachments::outgoing(prompt), sink);
}

void JournalClient::send_message_streaming(const std::string& session_id,
                                               const OutgoingMessage& message,
                                               const StreamSink& sink) {
    run_turn(session_id, message,
             apply_wire(message.apply), sink);
}

Result<Message> JournalClient::send_message(const std::string& session_id,
                                                const std::string& prompt) {
    return send_message(session_id, attachments::outgoing(prompt));
}

Result<Message> JournalClient::send_message(const std::string& session_id,
                                                const OutgoingMessage& message) {
    Result<Message> result = Result<Message>::failure("no reply");
    StreamSink sink;
    sink.on_done = [&](const Message& m) {
        result = Result<Message>::success(m);
    };
    sink.on_failure = [&](const SendFailure& failure) {
        result = Result<Message>::failure(failure.message);
    };
    run_turn(session_id, message, apply_wire(message.apply), sink);
    return result;
}

Result<Message> JournalClient::steer(const std::string& session_id,
                                        const std::string& prompt) {
    return steer(session_id, attachments::outgoing(prompt));
}

Result<Message> JournalClient::steer(const std::string& session_id,
                                        const OutgoingMessage& message) {
    Result<Message> result = Result<Message>::failure("no reply");
    StreamSink sink;
    sink.on_done = [&](const Message& m) {
        result = Result<Message>::success(m);
    };
    sink.on_failure = [&](const SendFailure& failure) {
        result = Result<Message>::failure(failure.message);
    };
    run_turn(session_id, message, apply_wire(message.apply), sink);
    return result;
}

Result<std::string> JournalClient::rename_session(
    const std::string& session_id, const std::string& title) {
    const auto fail = [](const std::string& why) {
        return Result<std::string>::failure(why);
    };

    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);

    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return fail("could not parse " + url);
    struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};

    const json attach_env = {
        {"sub", 1},
        {"payload",
         {{"cmd", "attach"},
          {"session_id", session_id},
          {"auth", credential_auth(cfg, token.value)}}}};
    const std::string attach_wire = attach_env.dump();
    if (!send_wire(conn, q, attach_wire))
        return fail("socket closed before attach was sent");

    const json hello = q.wait_for_type("hello", kReplyTimeoutSecs);
    if (hello.is_discarded()) {
        auth_.invalidate();
        return fail("no hello for " + session_id + " (" + q.why_closed() + ")");
    }
    if (str_or(hello, "type", "") == "error") {
        auth_.invalidate();
        return fail("attach refused: " +
                    str_or(hello, "message", "(no message)"));
    }
    // rename_v1 is announced on attach. An announcement list that exists and
    // omits it means this session cannot be renamed; an absent list is a shape
    // we do not know and is not evidence of anything, so it does not block.
    if (!wire::capabilities_from(hello).permits("rename_v1"))
        return fail("this session does not accept renames");

    const json rename_env = {{"sub", 1},
                             {"payload", {{"cmd", "rename"}, {"title", title}}}};
    const std::string rename_wire = rename_env.dump();
    if (!send_wire(conn, q, rename_wire))
        return fail("socket closed before rename was sent");

    // The durable session_renamed frame IS the acknowledgement; there is no
    // other ack to wait for, and nothing may be applied before it arrives.
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(kReplyTimeoutSecs);
    for (;;) {
        const json msg = q.wait_for_next(deadline);
        if (msg.is_discarded())
            return fail(q.closed_note("no rename echo for " + session_id));
        if (str_or(msg, "type", "") == "error")
            return fail(str_or(msg, "message", "rename refused"));
        if (str_or(msg, "type", "") != "frame") continue;
        SessionSummary echoed;
        if (journal::fold_session_renamed(msg.dump(), echoed))
            return Result<std::string>::success(echoed.title);
    }
}

// A press on a card: an ordinary input with no text, its element event in the
// metadata. The hello must advertise elements_v1, and its snapshot's input
// keys settle a keyed retry that already landed -- that send journals nothing
// new, so there would be no echo to wait for. Otherwise the durable
// user_input echo carrying our key is the acknowledgement, an error frame is
// the refusal, and twenty seconds of silence is unconfirmed.
Result<std::string> JournalClient::send_element_event(const std::string& session_id,
                                                          const ElementEventRequest& request) {
    const auto fail = [](const std::string& why) { return Result<std::string>::failure(why); };
    if (session_id.empty() || request.instance.empty() || request.event.empty() ||
        request.idempotency_key.empty())
        return fail("the press does not name a control");
    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);
    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return fail("could not parse " + url);
    struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};
    const json attach_env = {
        {"sub", 1},
        {"payload",
         {{"cmd", "attach"},
          {"session_id", session_id},
          {"auth", credential_auth(cfg, token.value)}}}};
    const std::string attach_wire = attach_env.dump();
    if (!send_wire(conn, q, attach_wire))
        return fail("socket closed before attach was sent");
    const json hello = q.wait_for_type("hello", kReplyTimeoutSecs);
    if (hello.is_discarded()) return fail("no hello for " + session_id + " (" + q.why_closed() + ")");
    if (str_or(hello, "type", "") == "error")
        return fail("attach refused: " + str_or(hello, "message", "(no message)"));
    if (!journal::hello_has_capability(hello.dump(), "elements_v1"))
        return fail("this session does not accept element interactions");
    const json& keys = obj_at(obj_at(hello, "state"), "input_keys");
    if (keys.contains(request.idempotency_key))
        return Result<std::string>::success(request.idempotency_key);
    const int64_t boundary = int_or(hello, "boundary", 0);
    json payload = json::parse(request.payload_json, nullptr, false);
    if (!payload.is_object()) payload = json::object();
    elements::Tap tap;
    tap.instance = request.instance;
    tap.event = request.event;
    tap.payload = std::move(payload);
    tap.revision = request.revision_seen;
    tap.key = request.idempotency_key;
    const json env = {{"sub", 1}, {"payload", elements::input_command(tap)}};
    const std::string wire = env.dump();
    if (!send_wire(conn, q, wire))
        return fail("socket closed before the press was sent");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    for (;;) {
        const json msg = q.wait_for_next(deadline);
        if (msg.is_discarded()) return fail(elements::kUnconfirmed);
        const std::string type = str_or(msg, "type", "");
        if (type == "error")
            return Result<std::string>::refusal(
                elements::refusal_reason(str_or(msg, "message", "the press was refused")));
        if (type != "frame" || str_or(msg, "frame", "") != "durable" ||
            int_or(msg, "seq", 0) <= boundary)
            continue;
        const json& e = obj_at(msg, "event");
        if (str_or(e, "type", "") == "user_input" &&
            str_or(e, "idempotency_key", "") == request.idempotency_key)
            return Result<std::string>::success(request.idempotency_key);
    }
}

Result<Client::WebReply> JournalClient::web_call(const std::string& method,
                                                    const std::string& path,
                                                    const std::string& body) {
    if (!supports_inbox_state())
        return Result<WebReply>::failure("the web app is not addressable from this journal server");
    const auto& cfg = web_auth_.config();
    std::string auth_error;
    const auto token = web_auth_.get(&auth_error);
    if (token.empty()) return Result<WebReply>::failure(auth_error);
    httplib::Client client(("http://" + cfg.host).c_str());
    hanabi::net::no_sigpipe(client);
    if (!cfg.proxy_host.empty() && cfg.proxy_port > 0)
        client.set_proxy(cfg.proxy_host.c_str(), cfg.proxy_port);
    client.set_follow_location(false);
    client.set_connection_timeout(5, 0);
    client.set_read_timeout(20, 0);
    httplib::Headers headers{
        {"Cookie", cfg.auth_cookie + "=" + token.value},
        {cfg.csrf_header, inbox_state::kCsrfHeaderValue},
        {"Accept", "application/json"}};
    add_app_id_header(headers, cfg);
    // Cards, folders, pins and preferences all come through here, and
    // their query ids, handles and slugs are vocabulary just as much as
    // a journal frame's are.
    const std::string sent = wire_names::outbound_text(body, vocabulary(cfg));
    httplib::Result res;
    if (method == "GET") res = client.Get(path, headers);
    else if (method == "POST") res = client.Post(path, headers, sent, "application/json");
    else if (method == "PATCH") res = client.Patch(path, headers, sent, "application/json");
    else if (method == "PUT") res = client.Put(path, headers, sent, "application/json");
    else if (method == "DELETE") res = client.Delete(path, headers);
    else return Result<WebReply>::failure("unsupported method " + method);
    if (!res) return Result<WebReply>::failure("the web app was unreachable: " + httplib::to_string(res.error()));
    if (res->status == 401 || res->status == 403) web_auth_.invalidate();
    return Result<WebReply>::success(
        WebReply{res->status, wire_names::inbound_text(res->body, vocabulary(cfg))});
}

Result<Client::WebReply> JournalClient::fetch_web_image(const std::string& path) {
    if (!supports_inbox_state()) return Result<WebReply>::failure("the web app is not addressable");
    const auto& cfg = web_auth_.config();
    if (path.rfind("/api/attachments/view",0)!=0 && path.rfind(cfg.file_image_path,0)!=0)
        return Result<WebReply>::failure("not a first-party picture route");
    std::string auth_error; const auto token = web_auth_.get(&auth_error);
    if (token.empty()) return Result<WebReply>::failure(auth_error);
    httplib::Client client(("http://" + cfg.host).c_str());
    hanabi::net::no_sigpipe(client);
    if (!cfg.proxy_host.empty() && cfg.proxy_port > 0) client.set_proxy(cfg.proxy_host.c_str(), cfg.proxy_port);
    client.set_follow_location(false);
    client.set_payload_max_length(16ull*1024*1024);
    client.set_connection_timeout(5,0); client.set_read_timeout(20,0);
    httplib::Headers headers{{"Cookie", cfg.auth_cookie+"="+token.value},
        {cfg.csrf_header, inbox_state::kCsrfHeaderValue},
        {"Accept","image/png,image/jpeg,image/gif,image/webp"}};
    add_app_id_header(headers, cfg);
    auto res = client.Get(path,headers);
    if (!res) return Result<WebReply>::failure("the picture was unreachable");
    if (res->status==401||res->status==403) web_auth_.invalidate();
    if (res->status!=200) return Result<WebReply>::failure("the picture route answered "+std::to_string(res->status));
    const std::string type=res->get_header_value("Content-Type");
    if (type.rfind("image/",0)!=0) return Result<WebReply>::failure("the picture route didn't return an image");
    return Result<WebReply>::success(WebReply{res->status,res->body});
}

// The web sidebar's pin: POST /api/session-overlay {sessionId, isPinned},
// on the same origin, cookie and CSRF header as the inbox state route.
// Never the Inbox star (inbox_session_state.starred_at): that is the Inbox's
// own, separate mark.
Result<bool> JournalClient::set_pinned(const std::string& session_id, bool pinned) {
    if (!supports_inbox_state())
        return Result<bool>::failure("the web app is not addressable from this journal server");
    if (!inbox_state::is_valid_session_id(session_id))
        return Result<bool>::failure("the session id is not one the web app accepts");
    const auto& cfg = web_auth_.config();
    std::string auth_error;
    const auto token = web_auth_.get(&auth_error);
    if (token.empty()) return Result<bool>::failure(auth_error);
    httplib::Client client(("http://" + cfg.host).c_str());
    hanabi::net::no_sigpipe(client);
    if (!cfg.proxy_host.empty() && cfg.proxy_port > 0)
        client.set_proxy(cfg.proxy_host.c_str(), cfg.proxy_port);
    client.set_follow_location(false);
    client.set_connection_timeout(5, 0);
    client.set_read_timeout(20, 0);
    httplib::Headers headers{
        {"Cookie", cfg.auth_cookie + "=" + token.value},
        {cfg.csrf_header, inbox_state::kCsrfHeaderValue},
        {"Accept", "application/json"}};
    add_app_id_header(headers, cfg);
    const std::string body = nlohmann::json{{"sessionId", session_id}, {"isPinned", pinned}}.dump();
    auto res = client.Post("/api/session-overlay", headers, body, "application/json");
    if (!res) return Result<bool>::failure("the web app was unreachable: " + httplib::to_string(res.error()));
    if (res->status == 401 || res->status == 403) web_auth_.invalidate();
    if (res->status != 200) return Result<bool>::failure("the web app answered " + std::to_string(res->status));
    return Result<bool>::success(pinned);
}

// The session's own archive state (spec 659): dial, attach, check the attach
// advertises archive_v1 when it advertises anything, send set_archived, and
// take the correlated archive_result -- its archived_at_unix_ms is the state
// that settled (present = archived).
Result<bool> JournalClient::set_archived(const std::string& session_id, bool archived) {
    const auto fail = [](const std::string& why) { return Result<bool>::failure(why); };
    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);
    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return fail("could not parse " + url);
    struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};
    const json attach_env = {
        {"sub", 1},
        {"payload",
         {{"cmd", "attach"},
          {"session_id", session_id},
          {"auth", credential_auth(cfg, token.value)}}}};
    const std::string attach_wire = attach_env.dump();
    if (!send_wire(conn, q, attach_wire))
        return fail("socket closed before attach was sent");
    const json hello = q.wait_for_type("hello", kReplyTimeoutSecs);
    if (hello.is_discarded()) return fail("no hello for " + session_id + " (" + q.why_closed() + ")");
    if (str_or(hello, "type", "") == "error")
        return fail("attach refused: " + str_or(hello, "message", "(no message)"));
    if (!wire::capabilities_from(hello).permits("archive_v1"))
        return fail("this journal server cannot archive sessions yet");
    const json env = {{"sub", 1}, {"payload", {{"cmd", "set_archived"}, {"archived", archived}}}};
    const std::string wire = env.dump();
    if (!send_wire(conn, q, wire))
        return fail("socket closed before the archive was sent");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kReplyTimeoutSecs);
    for (;;) {
        const json msg = q.wait_for_next(deadline);
        if (msg.is_discarded()) return fail(q.closed_note("no archive answer for " + session_id));
        const std::string type = str_or(msg, "type", "");
        if (type == "error") return fail(str_or(msg, "message", "archive refused"));
        if (type != "archive_result") continue;
        const bool settled = msg.contains("archived_at_unix_ms") &&
                             msg["archived_at_unix_ms"].is_number();
        return Result<bool>::success(settled);
    }
}

// Refile (spec 573): attach, take the boundary, send `refile` (the container
// key LEFT OUT is the move to Personal), and wait for the durable
// container_changed after the boundary whose container matches the WHOLE
// ref -- a concurrent refile from the web journals a different filing on the
// same subscription and must not settle this one. A quiet socket past the
// deadline is "unconfirmed", not done.
Result<bool> JournalClient::refile_session(const std::string& session_id,
                                              const std::string& space_id) {
    const auto fail = [](const std::string& why) { return Result<bool>::failure(why); };
    if (!space_id.empty() && !spaces::valid_id(space_id)) return fail("that Space id is not a person id");
    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);
    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return fail("could not parse " + url);
    struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};
    const json attach_env = {
        {"sub", 1},
        {"payload",
         {{"cmd", "attach"},
          {"session_id", session_id},
          {"auth", credential_auth(cfg, token.value)}}}};
    const std::string attach_wire = attach_env.dump();
    if (!send_wire(conn, q, attach_wire))
        return fail("socket closed before attach was sent");
    const json hello = q.wait_for_type("hello", kReplyTimeoutSecs);
    if (hello.is_discarded()) return fail("no hello for " + session_id + " (" + q.why_closed() + ")");
    if (str_or(hello, "type", "") == "error")
        return fail("attach refused: " + str_or(hello, "message", "(no message)"));
    // refile_v1 is owner-gated server-side, so its presence is also the
    // permission. The access check below stays for a hello that advertises
    // nothing at all.
    if (!wire::capabilities_from(hello).permits("refile_v1"))
        return fail("this session cannot be moved between Spaces");
    if (session_access_from_wire(str_or(hello, "access", "")) != SessionAccess::Owner &&
        hello.contains("access"))
        return fail("only the thread's owner can move it between Spaces");
    const int64_t boundary = int_or(hello, "boundary", 0);
    json payload = {{"cmd", "refile"}};
    if (!space_id.empty()) payload["container"] = {{"namespace", "group_space"}, {"id", space_id}};
    const json env = {{"sub", 1}, {"payload", payload}};
    const std::string wire = env.dump();
    if (!send_wire(conn, q, wire))
        return fail("socket closed before the move was sent");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    for (;;) {
        const json msg = q.wait_for_next(deadline);
        if (msg.is_discarded())
            return fail(q.closed_note("the move was sent but not confirmed; check the web app"));
        const std::string type = str_or(msg, "type", "");
        if (type == "error") return fail(str_or(msg, "message", "the move was refused"));
        if (type != "frame" || str_or(msg, "frame", "") != "durable" ||
            int_or(msg, "seq", 0) <= boundary)
            continue;
        const json& e = obj_at(msg, "event");
        if (str_or(e, "type", "") != "container_changed") continue;
        const json& c = obj_at(e, "container");
        const std::string got = c.is_object() && str_or(c, "namespace", "") == "group_space"
                                    ? str_or(c, "id", "")
                                    : std::string();
        const bool absent = !c.is_object() || c.empty();
        if (space_id.empty() ? absent : got == space_id) return Result<bool>::success(true);
    }
}

Result<std::string> JournalClient::compact_session(const std::string& session_id,
                                                      const CompactionRequest& request) {
    const auto fail = [](const std::string& why) {
        return Result<std::string>::failure(why);
    };
    if (session_id.empty()) return fail("no conversation to compact");
    if (request.idempotency_key.empty()) return fail("a compaction needs its idempotency key");

    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);

    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return fail("could not parse " + url);
    struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};

    const json attach_env = {
        {"sub", 1},
        {"payload",
         {{"cmd", "attach"},
          {"session_id", session_id},
          {"auth", credential_auth(cfg, token.value)}}}};
    const std::string attach_wire = attach_env.dump();
    if (!send_wire(conn, q, attach_wire))
        return fail("socket closed before attach was sent");
    const json hello = q.wait_for_type("hello", kReplyTimeoutSecs);
    if (hello.is_discarded())
        return fail("no hello for " + session_id + " (" + q.why_closed() + ")");
    if (str_or(hello, "type", "") == "error")
        return fail("attach refused: " + str_or(hello, "message", "unknown reason"));

    // The command has NO direct acknowledgement (spec 314): a successful send
    // proves SENT, and only the attach subscription's compact_requested /
    // compacting / compacted say queued, running, done. A typed `error`
    // inside a short window is a refusal (an old server answers the frame
    // with a generic invalid-message error) and is reported as one; the
    // window closing quietly is "sent", nothing more.
    const json env = {{"sub", 1},
                      {"payload", json::parse(journal::compact_command_json(request))}};
    const std::string wire = env.dump();
    if (!send_wire(conn, q, wire))
        return fail("socket closed before the compaction was sent");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;) {
        const json msg = q.wait_for_next(deadline);
        if (msg.is_discarded()) break;
        if (str_or(msg, "type", "") == "error")
            return Result<std::string>::refusal(str_or(msg, "message", "compaction refused"));
    }
    // Silence is "sent" only on a socket that stayed open through the
    // window; a socket that closed may have dropped the frame -- unknown.
    if (q.is_closed())
        return fail(q.closed_note("the connection closed before the compaction was confirmed sent"));
    return Result<std::string>::success(request.idempotency_key);
}


namespace journal {
// The wire shape of a patch (spec 115, RFC 7386 per knob): a knob the caller
// did not touch is ABSENT; a knob to unset is `null`; a value sets it.
json session_options_patch_json(const SessionOptionsPatch& patch) {
    json llm = json::object();
    if (patch.model.has_value())
        llm["model"] = patch.model->has_value() ? json(**patch.model) : json(nullptr);
    if (patch.effort.has_value())
        llm["effort"] = patch.effort->has_value() ? json(**patch.effort) : json(nullptr);
    if (patch.autocompact_pct.has_value())
        llm["autocompact_pct"] =
            patch.autocompact_pct->has_value() ? json(**patch.autocompact_pct) : json(nullptr);
    if (!patch.selection.empty()) llm["selection"] = patch.selection;
    if (patch.fast) llm["fast"] = *patch.fast;
    return json{{"llm", llm}};
}

// The echo: `options_changed` carries the session layer's COMPLETE merged
// options; the fold replaces what it holds. Untouched knobs come back as
// they were, so nothing here reads the patch.
bool fold_options_changed(const std::string& msg_json, SessionOptionsEcho& out) {
    json root = json::parse(msg_json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return false;
    const json& e = obj_at(root, "event");
    if (str_or(e, "type", "") != "options_changed") return false;
    const json& options = obj_at(e, "options");
    out.model = llm_model_of(options);
    out.effort = llm_effort_of(options);
    out.autocompact_pct = llm_autocompact_of(options);
    return true;
}

// Does the merged layer the server echoed SATISFY what we asked? Per touched
// knob: set -> the echo carries that value; unset -> the echo carries no pin.
// Untouched knobs are not read. This is the postcondition the caller wanted,
// checked on the authoritative echo -- not an inference from ordering.
bool echo_satisfies_patch(const SessionOptionsPatch& patch, const SessionOptionsEcho& echo) {
    if (patch.model.has_value()) {
        const std::string want = patch.model->has_value() ? **patch.model : std::string();
        if (echo.model != want) return false;
    }
    if (patch.effort.has_value()) {
        const std::string want = patch.effort->has_value() ? **patch.effort : std::string();
        if (echo.effort != want) return false;
    }
    return true;
}

// One message off the socket after our send, classified against OUR ask.
// The protocol carries no request id; two gates decide, the same two the
// platform's own client applies (the journal server, spec 115 FR5): (1) the
// BOUNDARY -- the hello names the journal seq the attach snapshot stands at,
// and only a DURABLE frame with seq > boundary is a change that happened
// after it; anything at or below is replay of history the snapshot already
// folded, whatever it says; (2) the POSTCONDITION -- the merged layer must
// reflect every knob the patch touched (set == value, unset == no pin;
// untouched knobs unconstrained), so a concurrent different change after the
// boundary is skipped too. A typed `error` on this connection answers the
// one command it has outstanding: refused. Everything else is ignored.
PatchSettle settle_options_patch(const std::string& msg_json, int64_t boundary,
                                 const SessionOptionsPatch& patch,
                                 SessionOptionsEcho& echo, std::string& refusal) {
    json root = json::parse(msg_json, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return PatchSettle::Ignore;
    const std::string type = str_or(root, "type", "");
    if (type == "error") {
        refusal = str_or(root, "message", "change refused");
        return PatchSettle::Refused;
    }
    if (type != "frame") return PatchSettle::Ignore;
    if (str_or(root, "frame", "") != "durable") return PatchSettle::Ignore;
    if (int_or(root, "seq", 0) <= boundary) return PatchSettle::Ignore;
    if (!fold_options_changed(msg_json, echo)) return PatchSettle::Ignore;
    return echo_satisfies_patch(patch, echo) ? PatchSettle::Settled : PatchSettle::Ignore;
}

// The production wait, over any message source: the hello has been read
// (its boundary is `boundary`) and the patch has been sent; read until the
// echo settles, the server refuses, or the source runs dry. A dry source is
// NOT a refusal: the outcome is unknown ("sent, not confirmed") and the
// caller must say so rather than retry blind.
Result<SessionOptionsEcho> await_options_patch(
    const std::function<nlohmann::json(std::chrono::steady_clock::time_point)>& next,
    std::chrono::steady_clock::time_point deadline, int64_t boundary,
    const SessionOptionsPatch& patch, const std::function<std::string()>& dry_note) {
    for (;;) {
        const json msg = next(deadline);
        if (msg.is_discarded())
            return Result<SessionOptionsEcho>::failure(dry_note());
        SessionOptionsEcho echo;
        std::string refusal;
        switch (settle_options_patch(msg.dump(), boundary, patch, echo, refusal)) {
            case PatchSettle::Settled:
                return Result<SessionOptionsEcho>::success(echo);
            case PatchSettle::Refused:
                return Result<SessionOptionsEcho>::refusal(refusal);
            case PatchSettle::Ignore:
                break;
        }
    }
}
}  // namespace journal

Result<SessionOptionsEcho> JournalClient::patch_session_options(
    const std::string& session_id, const SessionOptionsPatch& patch) {
    const auto fail = [](const std::string& why) {
        return Result<SessionOptionsEcho>::failure(why);
    };
    if (patch.empty()) return Result<SessionOptionsEcho>::refusal("nothing to change");

    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);

    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return fail("could not parse " + url);
    struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};

    const json attach_env = {
        {"sub", 1},
        {"payload",
         {{"cmd", "attach"},
          {"session_id", session_id},
          {"auth", credential_auth(cfg, token.value)}}}};
    const std::string attach_wire = attach_env.dump();
    if (!send_wire(conn, q, attach_wire))
        return fail("socket closed before attach was sent");

    const json hello = q.wait_for_type("hello", kReplyTimeoutSecs);
    if (hello.is_discarded()) {
        auth_.invalidate();
        return fail("no hello for " + session_id + " (" + q.why_closed() + ")");
    }
    if (str_or(hello, "type", "") == "error") {
        auth_.invalidate();
        return fail("attach refused: " +
                    str_or(hello, "message", "(no message)"));
    }

    // The hello's boundary: the journal seq the attach snapshot stands at.
    // Only a durable frame beyond it is a change that happened after.
    const int64_t boundary = int_or(hello, "boundary", 0);

    const json env = {{"sub", 1},
                      {"payload",
                       {{"cmd", "patch_session_options"},
                        {"patch", journal::session_options_patch_json(patch)}}}};
    const std::string wire = env.dump();
    if (!send_wire(conn, q, wire))
        return fail("socket closed before the change was sent");

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(kReplyTimeoutSecs);
    return journal::await_options_patch(
        [&q](std::chrono::steady_clock::time_point d) { return q.wait_for_next(d); },
        deadline, boundary, patch, [&q, &session_id] {
            return q.closed_note("no confirmation for " + session_id +
                                 " (sent, not confirmed)");
        });
}

// The bare interrupt: attach, send `{"cmd":"interrupt"}`, done. No text, no
// ack -- the same contract as input: the run's end arrives as frames on the
// live stream the loader already holds (run_finished), which is what turns the
// thread's state back to idle. the reference's JournalSocket.interrupt() is the
// same transmit-and-return.
Result<std::string> JournalClient::interrupt_session(
    const std::string& session_id) {
    const auto fail = [](const std::string& why) {
        return Result<std::string>::failure(why);
    };
    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);

    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return fail("could not parse " + url);
    struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};

    const json attach_env = {
        {"sub", 1},
        {"payload",
         {{"cmd", "attach"},
          {"session_id", session_id},
          {"auth", credential_auth(cfg, token.value)}}}};
    const std::string attach_wire = attach_env.dump();
    if (!send_wire(conn, q, attach_wire))
        return fail("socket closed before attach was sent");
    const json hello = q.wait_for_type("hello", kReplyTimeoutSecs);
    if (hello.is_discarded()) {
        auth_.invalidate();
        return fail("no hello for " + session_id + " (" + q.why_closed() + ")");
    }
    if (str_or(hello, "type", "") == "error") {
        auth_.invalidate();
        return fail("attach refused: " + str_or(hello, "message", "(no message)"));
    }
    const json env = {{"sub", 1}, {"payload", {{"cmd", "interrupt"}}}};
    const std::string wire = env.dump();
    if (!send_wire(conn, q, wire))
        return fail("socket closed before the interrupt was sent");
    return Result<std::string>::success("interrupt sent");
}

Result<std::uint64_t> JournalClient::send_input(const std::string& session_id,
                                                    const OutgoingMessage& message) {
    const auto fail = [](const std::string& why) {
        return Result<std::uint64_t>::failure(why);
    };
    if (!message.attachments.empty()) {
        StreamSink sink;
        const MessagePost posted =
            post_message(session_id, message, apply_wire(message.apply), sink);
        if (!posted.accepted) return fail(posted.failure.message);
        return Result<std::uint64_t>::success(posted.input_id);
    }
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);
    auto a = open_attached(auth_.config(), token.value, session_id);
    if (!a->error.empty()) return fail(a->error);
    const auto caps = wire::capabilities_from(a->hello);
    const json& keys = obj_at(obj_at(a->hello, "state"), "input_keys");
    if (!message.local_id.empty() && keys.contains(message.local_id))
        return Result<std::uint64_t>::success(0);  // already journaled
    if (!a->send(json::parse(journal::input_command_json(
            message.text, apply_wire(message.apply), message.local_id,
            caps.has("input_idempotency")))))
        return fail("socket closed before the input was sent");
    std::uint64_t input = 0;
    bool refused = false;
    const std::string why = await_event(
        *a, 20,
        [&](const json& msg, const json& e) {
            if (str_or(e, "type", "") != "user_input") return false;
            const std::string key = str_or(e, "idempotency_key", "");
            if (!key.empty() && key != message.local_id) return false;
            if (key.empty() && str_or(e, "text", "") != message.text) return false;
            input = static_cast<std::uint64_t>(int_or(msg, "seq", 0));
            return true;
        },
        &refused);
    if (!why.empty())
        return refused ? Result<std::uint64_t>::refusal(why) : fail(why);
    return Result<std::uint64_t>::success(input);
}

Result<std::string> JournalClient::queue_op(const std::string& session_id,
                                                QueueOpKind op, std::uint64_t input,
                                                const std::string& text) {
    const auto fail = [](const std::string& why) {
        return Result<std::string>::failure(why);
    };
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);
    auto a = open_attached(auth_.config(), token.value, session_id);
    if (!a->error.empty()) return fail(a->error);
    if (!wire::capabilities_from(a->hello).has("queue_item_ops_v1"))
        return Result<std::string>::refusal(
            "This connection does not offer queue controls.");
    // The ops are idempotent, which means a target a racing turn already
    // took produces no echo to wait for. The snapshot says whether it's
    // still there; "gone" is an answer the held-edit lifecycle needs.
    bool held = false;
    const json& queue = obj_at(a->hello, "state").contains("queue")
                            ? obj_at(a->hello, "state").at("queue")
                            : json::array();
    if (queue.is_array())
        for (const json& q : queue)
            if (static_cast<std::uint64_t>(int_or(q, "input", 0)) == input) held = true;
    if (!held) return Result<std::string>::success("gone");
    if (!a->send(json::parse(journal::queue_op_command_json(op, input, text))))
        return fail("socket closed before the queue change was sent");
    const char* echo = op == QueueOpKind::Deliver  ? "input_applied"
                       : op == QueueOpKind::Remove ? "queued_input_dropped"
                                                    : "queued_input_edited";
    bool refused = false;
    const std::string why = await_event(
        *a, 20,
        [&](const json&, const json& e) {
            return str_or(e, "type", "") == echo &&
                   static_cast<std::uint64_t>(int_or(e, "input", 0)) == input;
        },
        &refused);
    if (!why.empty()) return refused ? Result<std::string>::refusal(why) : fail(why);
    return Result<std::string>::success("done");
}

Result<std::vector<SkillCatalogEntry>> JournalClient::skill_catalog(
    const std::string& session_id) {
    const auto fail = [](const std::string& why) {
        return Result<std::vector<SkillCatalogEntry>>::failure(why);
    };
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);
    auto a = open_attached(auth_.config(), token.value, session_id);
    if (!a->error.empty()) return fail(a->error);
    if (!wire::capabilities_from(a->hello).has("skills_v1"))
        return Result<std::vector<SkillCatalogEntry>>::refusal("no session catalog");
    if (!a->send(json{{"cmd", "subscribe_skills"}}))
        return fail("socket closed before the catalog ask was sent");
    const json msg = a->q->wait_for_type("skills", 10);
    if (msg.is_discarded()) return fail(a->q->closed_note("the catalog did not arrive"));
    if (str_or(msg, "type", "") == "error")
        return fail(str_or(msg, "message", "the catalog was refused"));
    return Result<std::vector<SkillCatalogEntry>>::success(
        journal::parse_skill_catalog(msg.dump()));
}

Result<std::string> JournalClient::switch_to_sensitive(const std::string& session_id) {
    const auto fail = [](const std::string& why) {
        return Result<std::string>::failure(why);
    };
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);
    auto a = open_attached(auth_.config(), token.value, session_id);
    if (!a->error.empty()) return fail(a->error);
    if (!wire::capabilities_from(a->hello).has("control_mode_switch_v1"))
        return Result<std::string>::refusal(
            "This connection does not offer this command.");
    if (!a->send(json{{"cmd", "switch_control_mode"},
                      {"to_enter", json::array({"sensitive"})}}))
        return fail("socket closed before the switch was sent");
    bool refused = false;
    const std::string why = await_event(
        *a, 20,
        [](const json&, const json& e) {
            return str_or(e, "type", "") == "control_mode_changed";
        },
        &refused);
    if (!why.empty()) return refused ? Result<std::string>::refusal(why) : fail(why);
    return Result<std::string>::success("sensitive");
}

Result<std::string> JournalClient::exec_clear(const std::string& session_id,
                                                  const OutgoingMessage& message) {
    const auto fail = [](const std::string& why) {
        return Result<std::string>::failure(why);
    };
    if (!message.attachments.empty())
        return Result<std::string>::refusal(
            "A cleared conversation cannot start with attachments. Send or remove them first.");
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);
    auto a = open_attached(auth_.config(), token.value, session_id);
    if (!a->error.empty()) return fail(a->error);
    if (!wire::capabilities_from(a->hello).has("exec_v1"))
        return Result<std::string>::refusal(
            "This connection does not offer this command.");
    // Interrupt is refused by exec itself. A turn that's running finishes
    // first; an idle one clears at its next opportunity.
    const bool running = bool_or(obj_at(a->hello, "state"), "running", false);
    const char* apply = running ? "end_of_turn" : "after_tool_round";
    if (!a->send(json{{"cmd", "exec"},
                      {"apply", apply},
                      {"reason", "clear_context"},
                      {"input", {{"text", message.text}, {"apply", apply}}}}))
        return fail("socket closed before the clear was sent");
    bool refused = false;
    const std::string why = await_event(
        *a, 20,
        [](const json&, const json& e) {
            const std::string t = str_or(e, "type", "");
            return t == "lifecycle.exec_requested" || t == "lifecycle.exec_boundary";
        },
        &refused);
    if (!why.empty()) return refused ? Result<std::string>::refusal(why) : fail(why);
    return Result<std::string>::success("cleared");
}

hanabi::halt::Outcome JournalClient::set_halt_state(const std::string& session_id,
                                                       hanabi::halt::Intent intent) {
    using namespace hanabi::halt;
    Outcome out;
    out.intent = intent;
    const auto fail = [&](const std::string& why) {
        out.status = Status::Failed;
        out.detail = why;
        return out;
    };
    if (session_id.empty()) return fail("no conversation to " + std::string(verb(intent)));

    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);

    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return fail("could not parse " + url);
    struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};

    const json attach_env = {
        {"sub", 1},
        {"payload",
         {{"cmd", "attach"},
          {"session_id", session_id},
          {"auth", credential_auth(cfg, token.value)}}}};
    const std::string attach_wire = attach_env.dump();
    if (!send_wire(conn, q, attach_wire))
        return fail("socket closed before attach was sent");

    const json hello = q.wait_for_type("hello", kReplyTimeoutSecs);
    if (hello.is_discarded()) {
        auth_.invalidate();
        return fail("no hello for " + session_id + " (" + q.why_closed() + ")");
    }
    if (str_or(hello, "type", "") == "error") {
        auth_.invalidate();
        return fail("attach refused: " + str_or(hello, "message", "(no message)"));
    }
    if (!wire::capabilities_from(hello).has("halt_v1"))
        return fail("this connection may not halt or resume this conversation");

    {
        Session seen;
        apply_brakes_from_state(obj_at(hello, "state"), seen);
        out.observed = Observation::from_state(session_id, seen.halted, seen.halted_by,
                                               seen.halted_reason);
        out.observed_fresh = true;
    }
    if (satisfied(intent, out.observed)) {
        out.status = Status::Satisfied;
        out.mark_confirmed = true;
        return out;
    }
    if (out.observed.contained() && intent == Intent::Resume) {
        out.status = Status::Contained;
        out.detail = out.observed.contained_by;
        out.mark_confirmed = true;
        return out;
    }

    const int64_t boundary = int_or(hello, "boundary", 0);

    json payload = {{"cmd", verb(intent)}};
    if (subtree(intent)) payload["subtree"] = true;
    const json env = {{"sub", 1}, {"payload", payload}};
    const std::string wire = env.dump();
    if (!send_wire(conn, q, wire))
        return fail("socket closed before the " + std::string(verb(intent)) + " was sent");

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(kReplyTimeoutSecs);
    return await_echo(
        [&q](std::chrono::steady_clock::time_point d) { return q.wait_for_next(d); },
        deadline, boundary, intent, out.observed, [&q, &session_id, intent] {
            return q.closed_note(std::string(verb(intent)) + " sent to " + session_id +
                                 ", not confirmed");
        });
}

Result<ModelMenu> JournalClient::model_menu() {
    std::string error;
    const std::string reply = round_trip(R"({"cmd":"models"})", "models", &error);
    if (reply.empty()) return Result<ModelMenu>::failure(error);
    return Result<ModelMenu>::success(journal::parse_models_reply(reply));
}

Result<std::vector<NodeInfo>> JournalClient::list_nodes() {
    std::string error;
    const std::string reply = round_trip(R"({"cmd":"nodes"})", "nodes", &error);
    if (reply.empty()) return Result<std::vector<NodeInfo>>::failure(error);
    return Result<std::vector<NodeInfo>>::success(
        journal::parse_nodes_reply(reply));
}

Result<std::string> JournalClient::attach_node(const std::string& session_id,
                                                  const std::string& node_id) {
    const auto fail = [](const std::string& why) {
        return Result<std::string>::failure(why);
    };
    if (node_id.empty()) return fail("no node named");

    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);

    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return fail("could not parse " + url);
    struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};

    const json attach_env = {
        {"sub", 1},
        {"payload",
         {{"cmd", "attach"},
          {"session_id", session_id},
          {"auth", credential_auth(cfg, token.value)}}}};
    const std::string attach_wire = attach_env.dump();
    if (!send_wire(conn, q, attach_wire))
        return fail("socket closed before attach was sent");

    const json hello = q.wait_for_type("hello", kReplyTimeoutSecs);
    if (hello.is_discarded()) {
        auth_.invalidate();
        return fail("no hello for " + session_id + " (" + q.why_closed() + ")");
    }
    if (str_or(hello, "type", "") == "error") {
        auth_.invalidate();
        return fail("attach refused: " +
                    str_or(hello, "message", "(no message)"));
    }
    Session seen;
    journal::parse_attached_nodes(hello.dump(), seen);
    for (const std::string& n : seen.attached_nodes)
        if (n == node_id) return Result<std::string>::success(node_id);

    const json env = {{"sub", 1},
                      {"payload", {{"cmd", "attach_node"}, {"node_id", node_id}}}};
    const std::string wire = env.dump();
    if (!send_wire(conn, q, wire))
        return fail("socket closed before attach_node was sent");

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(kReplyTimeoutSecs);
    for (;;) {
        const json msg = q.wait_for_next(deadline);
        if (msg.is_discarded())
            return fail(q.closed_note("no attach echo for " + node_id));
        if (str_or(msg, "type", "") == "error")
            return fail(str_or(msg, "message", "attach_node refused"));
        if (str_or(msg, "type", "") != "frame") continue;
        const json& e = obj_at(msg, "event");
        const std::string type = str_or(e, "type", "");
        if ((type == "node_attached" || type == "node_reserved") &&
            str_or(e, "node_id", "") == node_id)
            return Result<std::string>::success(node_id);
    }
}

Result<std::string> JournalClient::resolve_ask(const std::string& session_id,
                                                  const PendingAsk& ask,
                                                  AskAction action,
                                                  const AskAnswer& answer) {
    const auto fail = [](const std::string& why) {
        return Result<std::string>::failure(why);
    };
    if (ask.kind == AskKind::Form && action == AskAction::Accept &&
        !elicitation::answer_has_content(ask, answer))
        return fail("nothing to submit yet");
    if (action == AskAction::Accept &&
        !elicitation::answer_within_cap(ask, answer))
        return fail("that answer is too long for one reply");

    const auto& cfg = auth_.config();
    std::string auth_err;
    const auto token = auth_.get(&auth_err);
    if (token.empty()) return fail(auth_err);

    const auto qOwned = std::make_shared<FrameQueue>();
    FrameQueue& q = *qOwned;
    const std::string url = ws_chat_url(cfg);
    ws_conn* conn = open_chat_socket(cfg, url, qOwned);
    if (conn == nullptr) return fail("could not parse " + url);
    struct Closer { ws_conn* c; ~Closer() { ws_close(c); } } closer{conn};

    const json attach_env = {
        {"sub", 1},
        {"payload",
         {{"cmd", "attach"},
          {"session_id", session_id},
          {"auth", credential_auth(cfg, token.value)}}}};
    const std::string attach_wire = attach_env.dump();
    if (!send_wire(conn, q, attach_wire))
        return fail("socket closed before attach was sent");

    const json hello = q.wait_for_type("hello", kReplyTimeoutSecs);
    if (hello.is_discarded()) {
        auth_.invalidate();
        return fail("no hello for " + session_id + " (" + q.why_closed() + ")");
    }
    if (str_or(hello, "type", "") == "error") {
        auth_.invalidate();
        return fail("attach refused: " +
                    str_or(hello, "message", "(no message)"));
    }

    bool still_pending = false;
    for (const PendingAsk& live : elicitation::asks_from_state(
             obj_at(hello, "state"), session_id))
        if (live.id() == ask.id()) still_pending = true;
    if (!still_pending) return fail(elicitation::kAskGoneReason);

    const std::string resolve_payload =
        elicitation::resolve_command_json(ask, action, answer);
    const json resolve_env = {
        {"sub", 1},
        {"payload", json::parse(resolve_payload, nullptr, false)}};
    const std::string resolve_wire = resolve_env.dump();
    if (!send_wire(conn, q, resolve_wire))
        return fail("socket closed before the answer was sent");

    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(ask.child_session.empty() ? kOwnSettleTimeoutSecs
                                                       : kChildSettleTimeoutSecs);
    for (;;) {
        const json msg = q.wait_for_next(deadline);
        if (msg.is_discarded()) {
            const std::string why =
                q.closed_note("no settlement for this question");
            std::vector<PendingAsk> live;
            if (!read_pending_asks(session_id, &live)) return fail(why);
            for (const PendingAsk& p : live)
                if (p.id() == ask.id()) return fail(why);
            return fail(elicitation::unconfirmed_reason(
                !ask.child_session.empty()));
        }
        if (str_or(msg, "type", "") == "error")
            return fail(str_or(msg, "message", "the answer was refused"));
        if (str_or(msg, "type", "") != "frame") continue;
        const std::string frame = msg.dump();
        if (!ask.child_session.empty()) {
            if (elicitation::fold_child_ask_retracted(frame, ask.child_session,
                                                      ask.seq))
                return Result<std::string>::success(
                    elicitation::action_word(action));
            continue;
        }
        std::uint64_t seq = 0;
        std::string settled;
        std::string by;
        if (elicitation::fold_ask_resolved(frame, &seq, &settled, &by) &&
            seq == ask.seq) {
            if (!elicitation::resolved_by_this_client(by))
                return fail(elicitation::kAskSettledElsewhereReason);
            return Result<std::string>::success(settled);
        }
    }
}

Result<ArtifactContent> JournalClient::fetch_artifact(
    const std::string& session_id, const ArtifactRef& ref) {
    if (session_id.empty() || ref.id.empty())
        return Result<ArtifactContent>::failure("The artifact has no address.");
    std::string auth_error;
    const auto token = auth_.get(&auth_error);
    if (token.empty()) return Result<ArtifactContent>::failure(auth_error);
    auto first = fetch_artifact_with(session_id, ref, token.value);
    // A REFUSED CREDENTIAL IS DROPPED AND THE READ TRIED ONCE MORE (the
    // reference's 0.8.9 fix). The cache keeps a token until its own
    // clock says it is stale; when the origin has stopped accepting it, every
    // read answered 401 -- and the 15-second transient retry asked again with
    // the SAME token -- until the cache turned over. A 401 now drops it and
    // retries once with a freshly minted one; a second 401 is final, and a 403
    // (an answer about the artifact, not the credential) is not retried.
    if (first.ok || first.value.http_status != 401) return first;
    auth_.invalidate();
    const auto fresh = auth_.get(&auth_error);
    if (fresh.empty() || fresh.value == token.value) return first;
    return fetch_artifact_with(session_id, ref, fresh.value);
}

bool JournalClient::artifact_get(
    const std::string& session_id, const ArtifactRef& ref,
    const std::string& tokenValue, bool whole,
    const std::function<bool(const char*, std::size_t)>& sink, int* status,
    std::string* media_type, std::string* file_name, std::uint64_t* total_bytes) {
    const auto& cfg = auth_.config();
    httplib::Client client(("http://" + cfg.host).c_str());
    hanabi::net::no_sigpipe(client);
    if (!cfg.proxy_host.empty() && cfg.proxy_port > 0)
        client.set_proxy(cfg.proxy_host.c_str(), cfg.proxy_port);
    client.set_connection_timeout(5, 0);
    client.set_read_timeout(60, 0);
    httplib::Headers headers{{cfg.credential_header, tokenValue}};
    add_app_id_header(headers, cfg);
    std::string path = "/artifacts/" + journal::percent_encode(ref.id) +
                       "/content?session=" +
                       journal::percent_encode(session_id);
    // A download omits the version and the path on purpose, as the
    // reference's does: the latest whole artifact is what a person means
    // by downloading it, not the one file a row happened to name.
    if (!whole && !ref.version.empty())
        path += "&version=" + journal::percent_encode(ref.version);
    if (!whole && !ref.file.empty())
        path += "&path=" + journal::percent_encode(ref.file);
    bool answered = false;
    *status = 0;
    *total_bytes = 0;
    auto res = client.Get(
        path.c_str(), headers,
        [&](const httplib::Response& r) {
            answered = true;
            *status = r.status;
            if (r.has_header("Content-Length"))
                *total_bytes =
                    std::strtoull(r.get_header_value("Content-Length").c_str(), nullptr, 10);
            *media_type = r.get_header_value("Content-Type");
            if (const auto semi = media_type->find(';'); semi != std::string::npos)
                media_type->erase(semi);
            while (!media_type->empty() && media_type->back() == ' ') media_type->pop_back();
            const std::string disposition = r.get_header_value("Content-Disposition");
            if (const auto at = disposition.find("filename=\""); at != std::string::npos) {
                const auto start = at + 10;
                const auto end = disposition.find('"', start);
                if (end != std::string::npos) *file_name = disposition.substr(start, end - start);
            }
            return true;
        },
        [&](const char* data, std::size_t n) {
            // An error body isn't the artifact, whatever shape it has.
            return *status == 200 ? sink(data, n) : false;
        });
    (void)res;  // a sink that stops the read cancels it, which isn't a failure
    return answered;
}

Result<ArtifactContent> JournalClient::fetch_artifact_with(
    const std::string& session_id, const ArtifactRef& ref,
    const std::string& tokenValue) {
    constexpr std::uint64_t cap = disk_cache::kArtifactMaxBytes;
    ArtifactContent out;
    int status = 0;
    const bool answered = artifact_get(
        session_id, ref, tokenValue, false,
        [&](const char* data, std::size_t n) {
            if (out.bytes.size() + n <= cap) {
                out.bytes.append(data, n);
                return true;
            }
            // Keep the prefix and stop reading. The read used to be refused
            // whole here, which left a large artifact with no preview, no
            // download and nothing to do about either.
            out.bytes.append(data, static_cast<std::size_t>(cap - out.bytes.size()));
            out.truncated = true;
            return false;
        },
        &status, &out.media_type, &out.file_name, &out.total_bytes);
    if (!answered)
        return Result<ArtifactContent>::failure("The artifact could not be reached.");
    if (status != 200) {
        auto r = Result<ArtifactContent>::failure(
            "The artifact read answered " + std::to_string(status) + ".");
        r.value.http_status = status;
        return r;
    }
    if (out.total_bytes > cap) out.truncated = true;
    return Result<ArtifactContent>::success(std::move(out));
}

Result<std::uint64_t> JournalClient::download_artifact(const std::string& session_id,
                                                           const ArtifactRef& ref,
                                                           const std::string& dest) {
    if (session_id.empty() || ref.id.empty() || dest.empty())
        return Result<std::uint64_t>::failure("The artifact has no address.");
    std::string auth_error;
    auto token = auth_.get(&auth_error);
    if (token.empty()) return Result<std::uint64_t>::failure(auth_error);
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::uint64_t written = 0;
        int status = 0;
        std::string media, file;
        std::uint64_t total = 0;
        bool wrote = true;
        {
            std::ofstream out(dest, std::ios::binary | std::ios::trunc);
            if (!out) return Result<std::uint64_t>::failure("That folder couldn't be written to.");
            const bool answered = artifact_get(
                session_id, ref, token.value, true,
                [&](const char* data, std::size_t n) {
                    out.write(data, static_cast<std::streamsize>(n));
                    written += n;
                    wrote = static_cast<bool>(out);
                    return wrote;
                },
                &status, &media, &file, &total);
            out.close();
            if (!answered) {
                std::error_code ec;
                std::filesystem::remove(dest, ec);
                return Result<std::uint64_t>::failure("The artifact could not be reached.");
            }
        }
        if (status == 200 && wrote && (total == 0 || written == total))
            return Result<std::uint64_t>::success(written);
        // A partial file with the right name is worse than no file.
        std::error_code ec;
        std::filesystem::remove(dest, ec);
        if (status != 401 || attempt == 1)
            return Result<std::uint64_t>::failure(
                status == 200 ? "The download stopped before it finished."
                              : "The artifact read answered " + std::to_string(status) + ".");
        auth_.invalidate();  // the preview read's rule: one fresh credential
        const auto fresh = auth_.get(&auth_error);
        if (fresh.empty() || fresh.value == token.value)
            return Result<std::uint64_t>::failure("The artifact read answered 401.");
        token = fresh;
    }
    return Result<std::uint64_t>::failure("The artifact could not be reached.");
}

Result<Session> JournalClient::get_session(const std::string& id) {
    return get_session(id, 200);
}
Result<Session> JournalClient::get_session_since(const std::string& id,
                                                    std::uint64_t since_seq,
                                                    int window) {
    if (since_seq == 0 || window <= 0) return get_session(id, window);
    std::string error;
    bool refused = false;
    Session session;
    session.summary.id = id;
    const std::string hello_json =
        attach_and_page(id, window, &session, &error, &refused, since_seq);
    if (hello_json.empty())
        return refused ? Result<Session>::refusal(error)
                       : Result<Session>::failure(error);
    return Result<Session>::success(std::move(session));
}

Result<Session> JournalClient::get_session(const std::string& id, int limit) {
    // One socket for the pair: attach binds the principal for this
    // subscription, and page inherits it. Splitting them across two sockets
    // would re-attach for nothing.
    std::string error;
    bool refused = false;
    Session session;
    session.summary.id = id;

    const std::string hello_json =
        attach_and_page(id, limit, &session, &error, &refused);
    if (hello_json.empty())
        return refused ? Result<Session>::refusal(error)
                       : Result<Session>::failure(error);
    return Result<Session>::success(std::move(session));
}

}  // namespace api
