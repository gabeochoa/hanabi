#include "disk_cache.h"
#include "transcript_export.h"
#include "wire_clock.h"
#include <branding.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>
#include <deque>
#include <functional>
#include <condition_variable>
#include <string>
#include <unordered_map>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../vendor/nlohmann/json.hpp"
#include "attachments.h"
#include "draft_key.h"
#include "../search/json_field_scan.h"
#include "../search/message_index.h"

namespace api::disk_cache {

namespace fs = std::filesystem;
using json = nlohmann::json;

// Per-backend cache namespace (see set_namespace). Empty = flat layout.
namespace {
std::string g_namespace;
std::atomic<std::uint64_t> g_epoch{1};
std::atomic<std::uint64_t> g_attachment_sequence{1};

// Short, filesystem-safe, stable token derived from an arbitrary key (e.g. a
// base URL). A tiny FNV-1a hash rendered hex — enough to separate distinct
// backends without leaking the URL into a path or colliding in practice.
std::string ns_token(const std::string& key) {
    std::uint64_t h = 1469598103934665603ULL;  // FNV-1a offset basis
    for (unsigned char c : key) {
        h ^= c;
        h *= 1099511628211ULL;  // FNV prime
    }
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(h));
    return std::string(buf);
}
}  // namespace

// Resolve the FLAT cache base (no namespace applied), used for one-time
// migration of a pre-namespacing cache into the namespaced dir.
static fs::path flat_cache_base() {
    if (const char* p = std::getenv("HANABI_CACHE_DIR"); p && *p) return p;
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
        return fs::path(xdg) / product_branding::kStorageName / "cache";
    if (const char* home = std::getenv("HOME"); home && *home)
        return fs::path(home) / ".config" / product_branding::kStorageName /
               "cache";
    return {};
}

// Defined below with the rest of the cache-size estimate; declared here
// because switching namespace switches DIRECTORY, and an estimate taken in one
// cache says nothing about another.
namespace { void invalidate_cache_size_estimate(); }

void set_namespace(const std::string& key, bool migrate_flat) {
    // Queued snapshots belong to the namespace they were taken in, and the
    // writer reads the namespace when it writes.
    flush_transcript_writes(std::chrono::milliseconds(5000));
    flush_session_writes(std::chrono::milliseconds(5000));
    flush_draft_writes();
    invalidate_content_index();  // a different namespace is a different corpus
    g_epoch.fetch_add(1, std::memory_order_relaxed);
    g_namespace = key.empty() ? std::string() : ns_token(key);
    invalidate_cache_size_estimate();
    if (g_namespace.empty() || !migrate_flat) return;

    // ONE-TIME MIGRATION: before namespacing, the cache lived flat directly in
    // …/cache/ (sessions.json + tx_*.json). Namespacing moves it to
    // …/cache/<hash>/. Without migrating, the upgrade ORPHANS a working cache —
    // the namespaced dir is empty, so a slow-/failed-network launch has nothing
    // to fall back to and blanks (exactly the regression this fixes). So on the
    // first namespaced run, if our dir has no session list yet but a flat one
    // exists, MOVE the flat cache files into the namespaced dir. Best-effort;
    // any failure just falls back to a cold fetch (never fatal).
    std::error_code ec;
    const fs::path flat = flat_cache_base();
    if (flat.empty()) return;
    const fs::path ns = flat / g_namespace;
    if (fs::exists(ns / "sessions.json", ec)) return;  // already migrated
    if (!fs::exists(flat / "sessions.json", ec)) return;  // nothing to migrate
    fs::create_directories(ns, ec);
    if (ec) return;
    // Move the flat sessions.json + every flat tx_*.json into the namespaced
    // dir. (Only the DIRECT children of flat/ — never recurse into other ns
    // subdirs.) rename() is atomic within a filesystem; ignore per-file errors.
    for (fs::directory_iterator it(flat, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::string name = it->path().filename().string();
        const bool isCache = (name == "sessions.json") ||
                             (name.rfind("tx_", 0) == 0 &&
                              name.size() > 4 &&
                              name.substr(name.size() - 5) == ".json");
        if (!isCache) continue;
        std::error_code mv;
        fs::rename(it->path(), ns / name, mv);
    }
}

// ---- path resolution (mirrors config.cpp / token_store.cpp) --------------
std::string cache_dir() {
    fs::path base;
    // Explicit override (used by tests to isolate from a real user cache).
    if (const char* p = std::getenv("HANABI_CACHE_DIR"); p && *p)
        base = p;
    else if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
        base = fs::path(xdg) / product_branding::kStorageName / "cache";
    else if (const char* home = std::getenv("HOME"); home && *home)
        base = fs::path(home) / ".config" /
               product_branding::kStorageName / "cache";
    else
        return "";
    // Scope to the active backend when a namespace is set, so distinct backends
    // never share (and pollute) each other's cache files.
    if (!g_namespace.empty()) base /= g_namespace;
    return base.string();
}

namespace {

bool ensure_dir(const std::string& dir) {
    if (dir.empty()) return false;
    std::error_code ec;
    fs::create_directories(dir, ec);
    return !ec;
}

// A session id may contain characters unsafe for a filename; keep only
// filename-safe chars and fall back to a short hash-ish tail otherwise.
std::string safe_name(const std::string& id) {
    std::string out;
    out.reserve(id.size());
    for (char c : id) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_')
            out.push_back(c);
        else
            out.push_back('_');
    }
    if (out.empty()) out = "unnamed";
    if (out.size() > 120) out = out.substr(0, 120);
    return out;
}

// ---- (de)serialization ---------------------------------------------------
// Every field added after the first cache file was written is read with a
// default that means "the file predates it": false, 0, empty. A cache from an
// older build therefore loads as a thread with no brakes rather than failing
// to load, and the first refresh replaces the guess with the server's answer.
json to_json(const SessionSummary& s) {
    json out{{"id", s.id},
                {"title", s.title},
                {"updated_at", s.updated_at},
                {"created_at", s.created_at},
                {"status", s.status},
                {"preview", s.preview},
                {"state", static_cast<int>(s.state)},
                {"tag", static_cast<int>(s.tag)},
                {"folder", s.folder},
                {"starred", s.starred},
                {"frozen", s.frozen},
                {"frozen_by", s.frozen_by},
                {"frozen_reason", s.frozen_reason},
                {"replies_paused", s.replies_paused},
                {"server_archived_at_ms", s.server_archived_at_ms},
                {"origin_application", s.origin_application},
                {"parent_id", s.parent_id},
                {"hidden", s.hidden},
                {"title_is_human", s.title_is_human}};
    // Only a readable set is ever written, and a refused one never reaches
    // here -- so what lands is Standard's empty set or nothing at all.
    if (s.control_modes) out["control_modes"] = *s.control_modes;
    if (s.last_event_unix_ms) out["last_event_unix_ms"] = *s.last_event_unix_ms;
    if (s.last_run_complete_unix_ms) out["last_run_complete_unix_ms"] = *s.last_run_complete_unix_ms;
    out["last_seq"] = s.last_seq;
    if (s.working_descendants) out["working_descendants"] = *s.working_descendants;
    if (s.parked_descendants) out["parked_descendants"] = *s.parked_descendants;
    if (!s.parked_wait.empty()) out["parked_wait"] = s.parked_wait;
    if (s.parked_since_unix_ms) out["parked_since_unix_ms"] = *s.parked_since_unix_ms;
    return out;
}

SessionSummary summary_from_json(const json& j) {
    SessionSummary s;
    s.id = j.value("id", "");
    s.title = j.value("title", "");
    s.updated_at = j.value("updated_at", (int64_t)0);
    s.created_at = j.value("created_at", (int64_t)0);
    s.status = j.value("status", "");
    s.preview = j.value("preview", "");
    s.state = static_cast<ThreadState>(
        j.value("state", static_cast<int>(ThreadState::Unknown)));
    s.tag = static_cast<ThreadTag>(
        j.value("tag", static_cast<int>(ThreadTag::None)));
    s.folder = j.value("folder", "");
    s.starred = j.value("starred", false);
    s.frozen = j.value("frozen", false);
    s.frozen_by = j.value("frozen_by", "");
    s.frozen_reason = j.value("frozen_reason", "");
    s.replies_paused = j.value("replies_paused", false);
    s.server_archived_at_ms = j.value("server_archived_at_ms", (int64_t)0);
    s.origin_application = j.value("origin_application", "");
    s.title_is_human = j.value("title_is_human", false);
    s.parent_id = j.value("parent_id", "");
    s.hidden = j.value("hidden", false);
    if (j.contains("control_modes")) {
        if (!j["control_modes"].is_array()) {
            s.control_modes_unreadable = true;
        } else {
            std::vector<std::string> modes;
            for (const auto& mode : j["control_modes"])
                if (mode.is_string()) modes.push_back(mode.get<std::string>());
                else s.control_modes_unreadable = true;
            if (!s.control_modes_unreadable) s.control_modes = std::move(modes);
        }
    }
    s.last_event_unix_ms = wire_clock::read_ms(j, "last_event_unix_ms");
    s.last_run_complete_unix_ms = wire_clock::read_ms(j, "last_run_complete_unix_ms");
    s.last_seq = j.value("last_seq", (int64_t)0);
    if (j.contains("working_descendants") && j["working_descendants"].is_number_integer())
        s.working_descendants = j["working_descendants"].get<int>();
    if (j.contains("parked_descendants") && j["parked_descendants"].is_number_integer())
        s.parked_descendants = j["parked_descendants"].get<int>();
    s.parked_wait = j.value("parked_wait", "");
    s.parked_since_unix_ms = wire_clock::read_ms(j, "parked_since_unix_ms");
    return s;
}

json to_json(const Attachment& attachment) {
    return json{{"path", attachment.path},
                {"name", attachment.name},
                {"media_type", attachment.media_type},
                {"file_id", attachment.file_id},
                {"size_bytes", attachment.size_bytes},
                {"capture_text", attachment.capture_text}};
}

Attachment attachment_from_json(const json& value) {
    Attachment attachment;
    if (!value.is_object()) return attachment;
    attachment.path = value.value("path", "");
    attachment.name = value.value("name", "");
    attachment.media_type = value.value("media_type", "");
    attachment.file_id = value.value("file_id", "");
    attachment.size_bytes = value.value("size_bytes", std::uint64_t{0});
    attachment.capture_text = value.value("capture_text", "");
    return attachment;
}

json to_json(const OutgoingMessage& message) {
    json files = json::array();
    for (const auto& attachment : message.attachments)
        files.push_back(to_json(attachment));
    return json{{"local_id", message.local_id},
                {"text", message.text},
                {"attachments", std::move(files)},
                {"auto_retry", message.auto_retry},
                {"apply", apply_wire(message.apply)},
                {"attachment_delivery_started",
                 message.attachment_delivery_started},
                {"target",
                 {{"pane_index", message.target.pane_index},
                  {"session_id", message.target.session_id},
                  {"draft_key", message.target.draft_key}}}};
}

OutgoingMessage outgoing_from_json(const json& value) {
    OutgoingMessage message;
    if (!value.is_object()) return message;
    message.local_id = value.value("local_id", "");
    message.text = value.value("text", "");
    message.auto_retry = value.value("auto_retry", true);
    message.apply = value.contains("apply")
                        ? apply_from_wire(value.value("apply", ""))
                        : value.value("interrupt", false) ? Apply::Interrupt
                                                          : Apply::AfterToolRound;
    message.attachment_delivery_started =
        value.value("attachment_delivery_started", false);
    if (value.contains("target") && value["target"].is_object()) {
        const auto& target = value["target"];
        message.target.pane_index = target.value("pane_index", -1);
        message.target.session_id = target.value("session_id", "");
        message.target.draft_key = target.value("draft_key", "");
    }
    if (value.contains("attachments") && value["attachments"].is_array())
        for (const auto& item : value["attachments"]) {
            Attachment attachment = attachment_from_json(item);
            if (!attachment.name.empty())
                message.attachments.push_back(std::move(attachment));
        }
    return message;
}

json element_to_json(const ElementFacts& f) {
    if (!f.present()) return json::object();
    return json{{"instance", f.instance},
                {"revision", f.revision},
                {"placement", f.placement},
                {"element", f.element},
                {"projection", f.projection},
                {"title", f.title},
                {"run", f.run},
                {"artifact_id", f.artifact_id},
                {"artifact_version_id", f.artifact_version_id},
                {"anchor_seq", f.anchor_seq},
                {"table_text", f.table_text},
                {"chart_source", f.chart_source},
                {"native_tone", f.native_tone},
                {"tree_json", f.tree_json},
                {"artifact_url", f.artifact_url}};
}

ElementFacts element_from_json(const json& j) {
    ElementFacts f;
    f.instance = j.value("instance", "");
    f.revision = j.value("revision", (uint64_t)0);
    f.placement = j.value("placement", "");
    f.element = j.value("element", "");
    f.projection = j.value("projection", "");
    f.title = j.value("title", "");
    f.run = j.value("run", (uint64_t)0);
    f.artifact_id = j.value("artifact_id", "");
    f.artifact_version_id = j.value("artifact_version_id", "");
    f.table_text = j.value("table_text", "");
    f.chart_source = j.value("chart_source", "");
    f.native_tone = j.value("native_tone", "");
    f.tree_json = j.value("tree_json", "");
    f.artifact_url = j.value("artifact_url", "");
    f.anchor_seq = j.value("anchor_seq", (uint64_t)0);
    return f;
}

json to_json(const Message& m) {
    // `kind` rides alongside `role`, not instead of it: a cached row that
    // loses its kind comes back as somebody speaking, which is exactly the
    // failure EventKind exists to end. Absent on read = Text, so a file
    // written before this field still loads as what it was.
    return json{{"id", m.id},
                {"local_id", m.local_id},
                {"role", static_cast<int>(m.role)},
                {"kind", static_cast<int>(m.kind)},
                {"text", m.text},
                {"created_at", m.created_at},
                {"subtitle", m.subtitle},
                {"image_path", m.image_path},
                {"attachments", [&m] {
                     json values = json::array();
                     for (const auto& attachment : m.attachments)
                         values.push_back(to_json(attachment));
                     return values;
                 }()},
                // The one dropped field that something READS after a restore:
                // find's `state:` operator resolves through tool_state_of(),
                // which is a lookup on this string. Without it a thread
                // restored from cache answered "no matches" to every state:
                // query, and answered it as a VALID query, so no hint said
                // why. docs/SEARCH.md S4.
                {"tool_status", m.tool_status},
                {"tool_result", m.tool_result},
                {"tool_duration_ms", m.tool_duration_ms},
                {"tool_node", m.tool_node},
                {"tool_background", m.tool_background},
                {"tool_timeout_ms", m.tool_timeout_ms},
                {"tool_intent_ms", m.tool_intent_ms},
                {"tool_dispatched_ms", m.tool_dispatched_ms},
                {"tool_detached_ms", m.tool_detached_ms},
                {"tool_settled_ms", m.tool_settled_ms},
                {"author_id", m.author_id},
                {"author_name", m.author_name},
                {"notice_info", m.notice_info},
                {"wake_detail", m.wake_detail},
                {"ask", json{{"kind", m.ask().kind},
                             {"tool", m.ask().tool},
                             {"action", m.ask().action},
                             {"by", m.ask().by},
                             {"answer", m.ask().answer},
                             {"child_session", m.ask().child_session},
                             {"settled_at", m.ask().settled_at}}},
                {"element", element_to_json(m.element())},
                {"run_outcome", m.run_outcome},
                {"run_note", m.run_note},
                {"artifact", json{{"id", m.artifact().id},
                                  {"version", m.artifact().version},
                                  {"file", m.artifact().file},
                                  {"media_type", m.artifact().media_type},
                                  {"size_bytes", m.artifact().size_bytes},
                                  {"file_count", m.artifact().file_count},
                                  {"hidden", m.artifact().hidden},
                                  {"shown_seq", m.artifact().shown_seq}}}};
}

Message message_from_json(const json& j) {
    Message m;
    m.id = j.value("id", "");
    m.local_id = j.value("local_id", "");
    m.role = static_cast<Role>(j.value("role", static_cast<int>(Role::Assistant)));
    m.text = j.value("text", "");
    m.created_at = j.value("created_at", (int64_t)0);
    m.subtitle = j.value("subtitle", "");
    m.image_path = j.value("image_path", "");
    if (j.contains("attachments") && j.at("attachments").is_array())
        for (const auto& value : j.at("attachments")) {
            Attachment attachment = attachment_from_json(value);
            if (!attachment.name.empty())
                m.attachments.push_back(std::move(attachment));
        }
    // Absent in files written before this was saved. Empty is what those
    // files behaved as, and it is also what "the backend said nothing"
    // means to tool_state_of, so an old file degrades to the old answer
    // rather than to a wrong one.
    m.tool_status = j.value("tool_status", "");
    m.tool_result = j.value("tool_result", "");
    m.tool_duration_ms = j.value("tool_duration_ms", (int64_t)0);
    m.tool_node = j.value("tool_node", "");
    m.tool_background = j.value("tool_background", false);
    m.tool_timeout_ms = j.value("tool_timeout_ms", (int64_t)0);
    m.tool_intent_ms = j.value("tool_intent_ms", (int64_t)0);
    m.tool_dispatched_ms = j.value("tool_dispatched_ms", (int64_t)0);
    m.tool_detached_ms = j.value("tool_detached_ms", (int64_t)0);
    m.tool_settled_ms = j.value("tool_settled_ms", (int64_t)0);
    m.author_id = j.value("author_id", "");
    m.author_name = j.value("author_name", "");
    m.notice_info = j.value("notice_info", "");
    m.wake_detail = j.value("wake_detail", "");
    if (j.contains("ask") && j.at("ask").is_object()) {
        const json& a = j.at("ask");
        m.ask_mut() = AskFacts{a.value("kind", ""), a.value("tool", ""),
                               a.value("action", ""), a.value("by", ""),
                               a.value("answer", ""), a.value("child_session", ""),
                               a.value("settled_at", (int64_t)0)};
    }
    m.kind = static_cast<EventKind>(
        j.value("kind", static_cast<int>(EventKind::Text)));
    if (j.contains("element") && j.at("element").is_object())
        m.element_mut() = element_from_json(j.at("element"));
    m.run_outcome = j.value("run_outcome", "");
    m.run_note = j.value("run_note", "");
    if (j.contains("artifact") && j.at("artifact").is_object()) {
        const json& a = j.at("artifact");
        m.artifact_mut().id = a.value("id", "");
        m.artifact_mut().version = a.value("version", "");
        m.artifact_mut().file = a.value("file", "");
        m.artifact_mut().media_type = a.value("media_type", "");
        m.artifact_mut().size_bytes = a.value("size_bytes", (std::uint64_t)0);
        m.artifact_mut().file_count = a.value("file_count", 0);
        m.artifact_mut().hidden = a.value("hidden", false);
        m.artifact_mut().shown_seq = a.value("shown_seq", (int64_t)0);
    }
    if (m.kind == EventKind::Artifact) m.image_path.clear();
    return m;
}

json to_json(const SubAgent& a) {
    return json{{"id", a.id},
                {"title", a.title},
                {"state", static_cast<int>(a.state)},
                {"note", a.note}};
}

SubAgent subagent_from_json(const json& j) {
    SubAgent a;
    a.id = j.value("id", "");
    a.title = j.value("title", "");
    a.state = static_cast<SubAgentState>(
        j.value("state", static_cast<int>(SubAgentState::Running)));
    a.note = j.value("note", "");
    return a;
}

json to_json(const SessionPlan& plan) {
    json steps = json::array();
    for (const auto& step : plan.steps) {
        steps.push_back({{"id", step.id},
                         {"text", step.text},
                         {"note", step.note},
                         {"status", static_cast<int>(step.status)}});
    }
    return {{"title", plan.title},
            {"steps", std::move(steps)},
            {"revision", plan.revision}};
}

std::optional<SessionPlan> plan_from_json(const json& j) {
    if (!j.is_object() || !j.contains("steps") || !j.at("steps").is_array() ||
        j.at("steps").empty())
        return std::nullopt;
    SessionPlan plan;
    plan.title = j.value("title", "");
    plan.revision = j.value("revision", int64_t{0});
    for (const auto& value : j.at("steps")) {
        if (!value.is_object()) continue;
        SessionPlanStep step;
        step.id = value.value("id", "");
        step.text = value.value("text", "");
        step.note = value.value("note", "");
        step.status = static_cast<SessionPlanStep::Status>(value.value(
            "status", static_cast<int>(SessionPlanStep::Status::Unknown)));
        plan.steps.push_back(std::move(step));
    }
    return plan.steps.empty() ? std::nullopt
                              : std::optional<SessionPlan>(std::move(plan));
}

json to_json(const SessionGoal& goal) {
    return {{"objective", goal.objective},
            {"done_when", goal.done_when},
            {"phase", static_cast<int>(goal.phase)},
            {"note", goal.note},
            {"set_by", goal.set_by},
            {"revision", goal.revision}};
}

std::optional<SessionGoal> goal_from_json(const json& j) {
    if (!j.is_object()) return std::nullopt;
    SessionGoal goal;
    goal.objective = j.value("objective", "");
    goal.done_when = j.value("done_when", "");
    goal.phase = static_cast<GoalPhase>(
        j.value("phase", static_cast<int>(GoalPhase::Unknown)));
    goal.note = j.value("note", "");
    goal.set_by = j.value("set_by", "");
    goal.revision = j.value("revision", int64_t{0});
    if (goal.objective.empty() && goal.phase == GoalPhase::Unknown)
        return std::nullopt;
    return goal;
}

std::string sessions_file() {
    const std::string dir = cache_dir();
    return dir.empty() ? "" : (fs::path(dir) / "sessions.json").string();
}

std::string transcript_file(const std::string& id) {
    const std::string dir = cache_dir();
    return dir.empty() ? ""
                       : (fs::path(dir) / ("tx_" + safe_name(id) + ".json"))
                             .string();
}

// ---- cache-size estimate, so the common case does not touch the disk ------
//
// trim_to_cap() used to call total_bytes() FIRST -- before it knew whether
// anything needed evicting -- and total_bytes() walks the whole cache
// directory with a file_size() stat per entry. The default cap is 1 GiB, so on
// essentially every save the answer is "under cap, nothing to do" and the walk
// was pure cost, on the FRAME THREAD (LoaderSystem::save_and_trim runs in the
// frame loop, not on the fetch's worker).
//
// MEASURED (tools/bench_data_layer.cpp, CLOCK_THREAD_CPUTIME_ID):
//     200 cache files    0.674 ms per save
//    2000 cache files    5.904 ms per save   (~3.0 us/file)
//
// The estimate below is deliberately an OVER-estimate, which is what makes it
// safe: it adds every byte written and never subtracts one. Overwriting a
// large transcript with a small one, or deleting a file outside a trim, both
// make the real total SMALLER than the estimate. So "estimate <= cap" proves
// "real total <= cap", and a trim that is genuinely needed can never be
// skipped. The reverse -- scanning when we did not have to -- is just the old
// behaviour, and it is what happens on the first call and after any eviction.
//
// It also re-scans unconditionally every kForceScanEvery calls, so drift from
// anything that writes to the cache dir behind our back self-corrects.
std::mutex g_size_mu;
std::uint64_t g_scanned_total = 0;     // total_bytes() at the last real scan
std::uint64_t g_written_since = 0;     // bytes written since that scan
bool g_have_scan = false;
unsigned g_since_force = 0;
constexpr unsigned kForceScanEvery = 64;

void note_cache_bytes_written(std::size_t n) {
    std::lock_guard<std::mutex> lk(g_size_mu);
    g_written_since += static_cast<std::uint64_t>(n);
}

void invalidate_cache_size_estimate() {
    std::lock_guard<std::mutex> lk(g_size_mu);
    g_have_scan = false;
    g_written_since = 0;
}

// Atomic-ish write: write to a temp file then rename, so a crash mid-write
// never leaves a half-written cache file that fails to parse.
bool write_file(const std::string& path, const std::string& content) {
    if (path.empty()) return false;
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out.good()) return false;
        out << content;
        if (!out.good()) return false;
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    note_cache_bytes_written(content.size());
    return true;
}

// The same atomic write, for a document too large to build first. The
// catalog cache is tens of megabytes live; making its JSON tree and a
// dumped copy of that tree left the process holding the allocator pages
// long after both had died.
template <typename Write>
bool write_file_streamed(const std::string& path, Write&& write) {
    if (path.empty()) return false;
    const std::string tmp = path + ".tmp";
    std::streampos bytes = 0;
    {
        char buffer[65536];
        std::ofstream out;
        out.rdbuf()->pubsetbuf(buffer, sizeof(buffer));
        out.open(tmp, std::ios::trunc | std::ios::binary);
        if (!out.good()) return false;
        write(out);
        out.flush();
        if (!out.good()) return false;
        bytes = out.tellp();
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    if (bytes > 0) note_cache_bytes_written(static_cast<std::size_t>(bytes));
    return true;
}

// ---- admission and the known-sensitive latch (see disk_cache.h) -----------
void drop_queued_transcript(const std::string& id);

struct SensitiveLatch {
    std::mutex mu;
    std::string dir;                     // the cache dir these ids belong to
    std::vector<std::string> order;      // learn order, oldest first
    std::unordered_set<std::string> ids;
    // Refused this launch, protected and unreadable sets included. The
    // durable latch holds only what the server positively called sensitive,
    // so this is what stops an unclassified write later in the same launch
    // from re-creating a protected transcript a refusal just erased.
    std::unordered_set<std::string> refused;
};
SensitiveLatch& sensitive_latch() {
    static auto* latch = new SensitiveLatch;
    return *latch;
}
constexpr std::size_t kSensitiveLatchCap = 2000;

std::string sensitive_latch_file(const std::string& dir) {
    return dir.empty() ? "" : (fs::path(dir) / "known_sensitive.json").string();
}

// The lock is held. A different cache dir is a different backend, so the
// ids reload with it rather than following the process across namespaces.
void load_sensitive_latch_locked(SensitiveLatch& latch) {
    const std::string dir = cache_dir();
    if (latch.dir == dir && !dir.empty()) return;
    latch.dir = dir;
    latch.order.clear();
    latch.ids.clear();
    latch.refused.clear();
    if (dir.empty()) return;
    std::ifstream in(sensitive_latch_file(dir));
    if (!in.good()) return;
    try {
        json doc;
        in >> doc;
        if (!doc.contains("ids") || !doc["ids"].is_array()) return;
        for (const auto& id : doc["ids"])
            if (id.is_string() && !id.get<std::string>().empty() &&
                latch.ids.insert(id.get<std::string>()).second)
                latch.order.push_back(id.get<std::string>());
    } catch (...) {
        latch.order.clear();
        latch.ids.clear();
    }
}

void save_sensitive_latch_locked(const SensitiveLatch& latch) {
    if (latch.dir.empty() || !ensure_dir(latch.dir)) return;
    json doc{{"version", 1}, {"ids", latch.order}};
    write_file(sensitive_latch_file(latch.dir), doc.dump());
}

// Learn one authoritative answer. Sensitive latches; anything else the
// server actually said releases the durable latch, because the question
// was asked again and answered. Absence never reaches here.
void learn_control_modes_locked(SensitiveLatch& latch, const std::string& id,
                                bool sensitive) {
    const bool already = latch.ids.count(id) != 0;
    if (sensitive == already) return;
    if (sensitive) {
        latch.ids.insert(id);
        latch.order.push_back(id);
        while (latch.order.size() > kSensitiveLatchCap) {
            latch.ids.erase(latch.order.front());
            latch.order.erase(latch.order.begin());
        }
    } else {
        latch.ids.erase(id);
        latch.order.erase(std::remove(latch.order.begin(), latch.order.end(), id),
                          latch.order.end());
    }
    save_sensitive_latch_locked(latch);
}

}  // namespace

Admission session_admission(const SessionSummary& session) {
    if (session.id.empty()) return Admission::Refused;
    SensitiveLatch& latch = sensitive_latch();
    std::lock_guard<std::mutex> lk(latch.mu);
    load_sensitive_latch_locked(latch);
    if (session.control_modes || session.control_modes_unreadable) {
        // An unreadable set is not an answer about sensitivity, so it
        // neither latches nor releases; it only refuses this launch.
        if (!session.control_modes_unreadable)
            learn_control_modes_locked(latch, session.id, session_is_sensitive(session));
        if (session_modes_refuse_storage(session)) {
            latch.refused.insert(session.id);
            return Admission::Refused;
        }
        latch.refused.erase(session.id);
        return Admission::Standard;
    }
    if (latch.ids.count(session.id) != 0 || latch.refused.count(session.id) != 0)
        return Admission::Refused;
    return Admission::Unclassified;
}

bool known_sensitive(const std::string& id) {
    SensitiveLatch& latch = sensitive_latch();
    std::lock_guard<std::mutex> lk(latch.mu);
    load_sensitive_latch_locked(latch);
    return latch.ids.count(id) != 0 || latch.refused.count(id) != 0;
}

std::unordered_set<std::string> known_sensitive_ids() {
    SensitiveLatch& latch = sensitive_latch();
    std::lock_guard<std::mutex> lk(latch.mu);
    load_sensitive_latch_locked(latch);
    std::unordered_set<std::string> out = latch.ids;
    out.insert(latch.refused.begin(), latch.refused.end());
    return out;
}

void erase_cached_transcript(const std::string& id) {
    if (id.empty()) return;
    drop_queued_transcript(id);
    erase_search_digest(id);  // words are content too
    const std::string path = transcript_file(id);
    if (!path.empty()) {
        std::error_code ec;
        fs::remove(path, ec);
        ec.clear();
        fs::remove(path + ".tmp", ec);
    }
    invalidate_cache_size_estimate();
    invalidate_content_index();  // the search memo and corpus must not keep it
}

void note_control_modes(const std::string& id,
                        const std::optional<std::vector<std::string>>& modes,
                        bool unreadable) {
    if (id.empty() || (!modes && !unreadable)) return;
    SessionSummary probe;
    probe.id = id;
    probe.control_modes = modes;
    probe.control_modes_unreadable = unreadable;
    if (session_admission(probe) == Admission::Refused) erase_cached_transcript(id);
}

namespace {
// A catalog as this cache may hold it: refused rows leave, and so do the
// transcripts behind them. Titles are content, which is why the row goes
// rather than only the body.
std::vector<SessionSummary> admitted_catalog(
    std::vector<SessionSummary> sessions) {
    sessions.erase(
        std::remove_if(sessions.begin(), sessions.end(),
                       [](const SessionSummary& s) {
                           if (session_admission(s) != Admission::Refused)
                               return false;
                           erase_cached_transcript(s.id);
                           return true;
                       }),
        sessions.end());
    return sessions;
}
}  // namespace

Result<Attachment> retain_attachment(const Attachment& attachment) {
    if (attachment.path.empty())
        return Result<Attachment>::failure("The selected file is no longer available.");
    const fs::path source(attachment.path);
    const std::string root = cache_dir();
    if (root.empty())
        return Result<Attachment>::failure("The attachment cache is unavailable.");
    const fs::path dir = fs::path(root) / "attachments";
    if (!ensure_dir(dir.string()))
        return Result<Attachment>::failure("The attachment cache is unavailable.");

    std::error_code ec;
    const fs::path sourceCanonical = fs::weakly_canonical(source, ec);
    ec.clear();
    const fs::path dirCanonical = fs::weakly_canonical(dir, ec);
    if (!ec && sourceCanonical.parent_path() == dirCanonical)
        return Result<Attachment>::success(attachment);

    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto seq = g_attachment_sequence.fetch_add(1, std::memory_order_relaxed);
    const std::string base = safe_name(source.stem().string());
    const std::string ext = source.extension().string();
    const fs::path target =
        dir / (std::to_string(now) + "-" + std::to_string(seq) + "-" + base + ext);
    const fs::path temp = target.string() + ".tmp";
    fs::copy_file(source, temp, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        return Result<Attachment>::failure(
            "The selected file could not be retained.");
    }
    fs::rename(temp, target, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        return Result<Attachment>::failure("The selected file could not be retained.");
    }
    Attachment retained = attachment;
    retained.path = target.string();
    retained.size_bytes = fs::file_size(target, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(target, ignored);
        return Result<Attachment>::failure(
            "The selected file could not be retained.");
    }
    note_cache_bytes_written(retained.size_bytes);
    return Result<Attachment>::success(std::move(retained));
}

void remove_retained_attachment(const Attachment& attachment) {
    if (attachment.path.empty()) return;
    const std::string root = cache_dir();
    if (root.empty()) return;
    const fs::path dir = fs::path(root) / "attachments";
    std::error_code ec;
    const fs::path candidate = fs::weakly_canonical(attachment.path, ec);
    if (ec) return;
    const fs::path parent = fs::weakly_canonical(dir, ec);
    if (ec || candidate.parent_path() != parent) return;
    fs::remove(candidate, ec);
    invalidate_cache_size_estimate();
}

// ---- session list --------------------------------------------------------
namespace {
struct SessionsWriter {
    std::mutex mu;
    std::condition_variable work;
    std::condition_variable idle;
    struct Snapshot {
        std::vector<SessionSummary> hot;
        std::optional<ColdCatalog> cold;
    };
    std::optional<Snapshot> pending;
    std::optional<Snapshot> inflight;
    bool started = false;
    [[nodiscard]] bool quiet() const { return !pending && !inflight; }
};

SessionsWriter& sessions_writer() {
    static auto* w = new SessionsWriter;
    return *w;
}
}  // namespace

namespace {
void save_snapshot(const SessionsWriter::Snapshot& snapshot) {
    if (!ensure_dir(cache_dir())) return;
    write_file_streamed(sessions_file(), [&](std::ofstream& out) {
        out << "{\"version\":1,\"sessions\":[";
        bool first = true;
        const auto take = [&](const SessionSummary& s) {
            if (session_admission(s) == Admission::Refused) {
                erase_cached_transcript(s.id);
                return;
            }
            if (!first) out << ',';
            first = false;
            out << to_json(s).dump();
        };
        for (const auto& s : snapshot.hot) take(s);
        if (snapshot.cold) snapshot.cold->scan_rows(take);
        out << "]}";
    });
}
}  // namespace

void save_sessions(const std::vector<SessionSummary>& sessions) {
    if (!ensure_dir(cache_dir())) return;
    // One row of JSON at a time. This used to copy the whole catalog to
    // filter it, build a nlohmann tree for every row, then dump that tree
    // into another whole-file string -- three catalogs beside the one the
    // writer was already holding, on every poll that landed.
    write_file_streamed(sessions_file(), [&](std::ofstream& out) {
        out << "{\"version\":1,\"sessions\":[";
        bool first = true;
        for (const auto& s : sessions) {
            if (session_admission(s) == Admission::Refused) {
                erase_cached_transcript(s.id);
                continue;
            }
            if (!first) out << ',';
            first = false;
            out << to_json(s).dump();
        }
        out << "]}";
    });
}

namespace {
void sessions_writer_loop() {
    SessionsWriter& w = sessions_writer();
    std::unique_lock<std::mutex> lk(w.mu);
    for (;;) {
        w.work.wait(lk, [&] { return w.pending.has_value(); });
        w.inflight = std::move(w.pending);
        w.pending.reset();
        lk.unlock();
        save_snapshot(*w.inflight);
        lk.lock();
        w.inflight.reset();
        if (w.quiet()) w.idle.notify_all();
    }
}

void discard_session_writes() {
    SessionsWriter& w = sessions_writer();
    std::unique_lock<std::mutex> lk(w.mu);
    w.pending.reset();
    w.idle.wait(lk, [&] { return !w.inflight.has_value(); });
}
}  // namespace

void save_sessions_async(std::vector<SessionSummary> sessions) {
    save_sessions_async(std::move(sessions), ColdCatalog{});
}

void save_sessions_async(std::vector<SessionSummary> sessions,
                         ColdCatalog cold) {
    // Admitted before it is queued, not when it is written: load_sessions
    // answers from the pending snapshot, so a refused row queued whole
    // would be readable for as long as the writer took to reach it. Cold
    // rows were admitted before they were parked, and the writer checks
    // each one again as it scans.
    sessions = admitted_catalog(std::move(sessions));
    SessionsWriter& w = sessions_writer();
    std::lock_guard<std::mutex> lk(w.mu);
    w.pending = SessionsWriter::Snapshot{std::move(sessions), std::move(cold)};
    if (!w.started) {
        w.started = true;
        std::thread(sessions_writer_loop).detach();
    }
    w.work.notify_one();
}

bool flush_session_writes(std::chrono::milliseconds limit) {
    SessionsWriter& w = sessions_writer();
    std::unique_lock<std::mutex> lk(w.mu);
    if (!w.started || w.quiet()) return true;
    return w.idle.wait_for(lk, limit, [&] { return w.quiet(); });
}

namespace {
// The session rows out of sessions.json, one object at a time. Parsing
// the file whole built a node for every field of every row before the
// first summary existed; live that's tens of megabytes of JSON turning
// into hundreds of megabytes of tree on the frame that wants an instant
// stale paint. The format is this cache's own, so the scan only has to
// find the sessions array and hand each balanced object to the parser,
// which still decides whether the row itself is readable.
std::optional<std::vector<SessionSummary>> read_sessions_file(
    const std::string& path) {
    char buffer[65536];
    std::ifstream in;
    in.rdbuf()->pubsetbuf(buffer, sizeof(buffer));
    in.open(path, std::ios::binary);
    if (!in.good()) return std::nullopt;
    const auto skip_space = [&] {
        int c;
        do c = in.get(); while (c == ' ' || c == '\t' || c == '\n' || c == '\r');
        return c;
    };
    // Up to the sessions key there's only the envelope. Strings are read
    // as strings, so a key can't be found inside some other value.
    bool found = false;
    for (int c = in.get(); c != EOF && !found; c = in.get()) {
        if (c != '"') continue;
        std::string key;
        bool escaped = false;
        for (int d = in.get(); d != EOF; d = in.get()) {
            if (escaped) { key += static_cast<char>(d); escaped = false; continue; }
            if (d == '\\') { escaped = true; continue; }
            if (d == '"') break;
            key += static_cast<char>(d);
        }
        found = key == "sessions";
        if (found) break;
    }
    if (!found || skip_space() != ':' || skip_space() != '[')
        return std::nullopt;
    std::vector<SessionSummary> out;
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (!ec && size > 0) out.reserve(size / 512 + 1025);
    while (true) {
        int c = skip_space();
        if (c == ',') c = skip_space();
        if (c == ']') return out;
        if (c != '{') return std::nullopt;
        std::string row = "{";
        int depth = 1;
        bool in_string = false, escaped = false;
        while (depth > 0) {
            const int d = in.get();
            if (d == EOF) return std::nullopt;
            row += static_cast<char>(d);
            if (in_string) {
                if (escaped) escaped = false;
                else if (d == '\\') escaped = true;
                else if (d == '"') in_string = false;
                continue;
            }
            if (d == '"') in_string = true;
            else if (d == '{' || d == '[') ++depth;
            else if (d == '}' || d == ']') --depth;
        }
        const json parsed = json::parse(row, nullptr, false);
        if (parsed.is_discarded() || !parsed.is_object()) return std::nullopt;
        if (out.size() == out.capacity()) out.reserve(out.size() + 8192);
        out.push_back(summary_from_json(parsed));
    }
}
}  // namespace

std::optional<std::vector<SessionSummary>> load_sessions() {
    {
        SessionsWriter& w = sessions_writer();
        std::lock_guard<std::mutex> lk(w.mu);
        const auto materialise = [](const SessionsWriter::Snapshot& snap) {
            std::vector<SessionSummary> out = snap.hot;
            if (snap.cold)
                snap.cold->scan_rows(
                    [&](const SessionSummary& s) { out.push_back(s); });
            return out;
        };
        if (w.pending) return materialise(*w.pending);
        if (w.inflight) return materialise(*w.inflight);
    }
    const std::string path = sessions_file();
    if (path.empty()) return std::nullopt;
    try {
        auto stored = read_sessions_file(path);
        if (!stored) return std::nullopt;
        // A file an older build wrote is purged on the read that finds it,
        // not left for the next catalog write: a launch that never reaches
        // the network would otherwise keep painting and keeping it.
        const std::size_t before = stored->size();
        std::vector<SessionSummary> out = admitted_catalog(std::move(*stored));
        if (out.size() != before) save_sessions(out);
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

// ---- creation times --------------------------------------------------------
// One small map, id -> unix seconds, kept apart from sessions.json because a
// list refresh rewrites that file from rows that carry no creation time.
void save_created_at(const std::unordered_map<std::string, std::int64_t, hanabi::TextHash, std::equal_to<>>& times) {
    if (!ensure_dir(cache_dir())) return;
    json obj = json::object();
    for (const auto& [id, secs] : times)
        if (secs > 0) obj[id] = secs;
    json doc{{"version", 1}, {"created_at", std::move(obj)}};
    write_file((fs::path(cache_dir()) / "created_at.json").string(), doc.dump());
}

std::unordered_map<std::string, std::int64_t> load_created_at() {
    std::unordered_map<std::string, std::int64_t> out;
    const std::string dir = cache_dir();
    if (dir.empty()) return out;
    std::ifstream in(fs::path(dir) / "created_at.json");
    if (!in.good()) return out;
    try {
        json doc;
        in >> doc;
        if (!doc.contains("created_at") || !doc["created_at"].is_object()) return out;
        for (const auto& [id, v] : doc["created_at"].items())
            if (v.is_number_integer() && v.get<std::int64_t>() > 0)
                out[id] = v.get<std::int64_t>();
    } catch (...) {
        out.clear();
    }
    return out;
}

// ---- transcripts ---------------------------------------------------------
void save_transcript(const Session& session) {
    if (session.summary.id.empty()) return;
    if (session_admission(session.summary) == Admission::Refused) {
        erase_cached_transcript(session.summary.id);
        return;
    }
    if (!ensure_dir(cache_dir())) return;
    json msgs = json::array();
    for (const auto& m : session.messages) msgs.push_back(to_json(m));
    json subs = json::array();
    for (const auto& a : session.sub_agents) subs.push_back(to_json(a));
    // Without has_more_older a cached windowed transcript loses "load older".
    json doc{{"version", 1},
             {"summary", to_json(session.summary)},
             {"messages", std::move(msgs)},
             {"sub_agents", std::move(subs)},
             {"has_more_older", session.has_more_older}};
    if (session.plan) doc["plan"] = to_json(*session.plan);
    if (session.goal) doc["goal"] = to_json(*session.goal);
    write_file(transcript_file(session.summary.id), doc.dump());
    // A mode change can land while this write is in flight. Asking again
    // after it is what stops a snapshot taken before the change from
    // re-creating what the refusal erased.
    if (known_sensitive(session.summary.id)) {
        erase_cached_transcript(session.summary.id);
        return;
    }
    invalidate_content_index();  // the corpus changed under the search memo
}

// ---- the background transcript writer (see disk_cache.h) -----------------
namespace {
struct TranscriptWriter {
    std::mutex mu;
    std::condition_variable work;  // the worker waits here
    std::condition_variable idle;  // flushes and discards wait here
    struct Pending {
        Session session;
        std::chrono::steady_clock::time_point first;  // when the burst began
    };
    std::unordered_map<std::string, Pending> pending;
    std::deque<std::string> order;  // ids, in first-snapshot order
    std::optional<Session> inflight;  // being written (read-through)
    std::string inflightId;
    std::uint64_t cap = 0;
    bool trimDue = false;
    bool busy = false;
    bool paused = false;
    bool started = false;
    int flushers = 0;
    TranscriptWriterStats stats;
    [[nodiscard]] bool quiet() const { return order.empty() && !trimDue && !busy; }
};

// Leaked on purpose: its thread is detached and may outlive static teardown.
TranscriptWriter& writer() {
    static auto* w = new TranscriptWriter;
    return *w;
}

void writer_loop() {
    TranscriptWriter& w = writer();
    std::unique_lock<std::mutex> lk(w.mu);
    for (;;) {
        w.work.wait(lk, [&] { return !w.paused && (!w.order.empty() || w.trimDue); });
        if (!w.order.empty()) {
            // Coalesce: let a burst finish (unless someone is waiting).
            const auto due = w.pending[w.order.front()].first + kTranscriptCoalesce;
            if (w.flushers == 0 && std::chrono::steady_clock::now() < due) {
                w.work.wait_until(lk, due, [&] { return w.flushers > 0 || w.paused; });
                continue;
            }
            const std::string id = w.order.front();
            w.order.pop_front();
            auto node = w.pending.extract(id);
            w.inflight = std::move(node.mapped().session);
            w.inflightId = id;
            w.busy = true;
            lk.unlock();
            const auto t0 = std::chrono::steady_clock::now();
            save_transcript(*w.inflight);  // read-only while readers may copy it
            const double ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            lk.lock();
            w.inflight.reset();
            w.inflightId.clear();
            w.busy = false;
            w.trimDue = true;
            ++w.stats.written;
            w.stats.workerMs += ms;
            w.stats.maxWriteMs = std::max(w.stats.maxWriteMs, ms);
        } else if (w.trimDue) {
            // Once per drained queue, not once per write.
            w.trimDue = false;
            w.busy = true;
            const std::uint64_t cap = w.cap;
            lk.unlock();
            const auto t0 = std::chrono::steady_clock::now();
            trim_to_cap(cap);
            const double ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            lk.lock();
            w.busy = false;
            w.stats.workerMs += ms;
        }
        if (w.quiet()) w.idle.notify_all();
    }
}

void discard_transcript_writes() {
    TranscriptWriter& w = writer();
    std::unique_lock<std::mutex> lk(w.mu);
    w.stats.discarded += w.order.size();
    w.pending.clear();
    w.order.clear();
    w.trimDue = false;
    w.idle.wait(lk, [&] { return !w.busy; });
}

void drop_queued_transcript(const std::string& id) {
    TranscriptWriter& w = writer();
    std::lock_guard<std::mutex> lk(w.mu);
    if (w.pending.erase(id) != 0) ++w.stats.discarded;
    w.order.erase(std::remove(w.order.begin(), w.order.end(), id), w.order.end());
    // An in-flight write cannot be recalled; save_transcript asks the latch
    // again after it lands and erases what it wrote.
}
}  // namespace

void save_transcript_async(Session session, std::uint64_t cap_bytes) {
    if (session.summary.id.empty()) return;
    // Refused at the door for the same reason the catalog is: the queue is
    // read through, so a queued sensitive snapshot is already readable.
    if (session_admission(session.summary) == Admission::Refused) {
        erase_cached_transcript(session.summary.id);
        return;
    }
    TranscriptWriter& w = writer();
    std::lock_guard<std::mutex> lk(w.mu);
    if (!w.started) {
        w.started = true;
        std::thread(writer_loop).detach();
        std::atexit([] { flush_transcript_writes(); });
    }
    const std::string id = session.summary.id;
    ++w.stats.enqueued;
    w.cap = cap_bytes;
    if (auto it = w.pending.find(id); it != w.pending.end()) {
        it->second.session = std::move(session);  // the newest wins; its place and clock stay
        ++w.stats.coalesced;
    } else {
        w.pending.emplace(id, TranscriptWriter::Pending{std::move(session), std::chrono::steady_clock::now()});
        w.order.push_back(id);
    }
    w.work.notify_one();
}

bool flush_transcript_writes(std::chrono::milliseconds limit) {
    TranscriptWriter& w = writer();
    std::unique_lock<std::mutex> lk(w.mu);
    if (!w.started || w.quiet()) return true;
    ++w.flushers;
    w.work.notify_all();
    const bool done = w.idle.wait_for(lk, limit, [&] { return w.quiet(); });
    --w.flushers;
    return done;
}

TranscriptWriterStats transcript_writer_stats() {
    TranscriptWriter& w = writer();
    std::lock_guard<std::mutex> lk(w.mu);
    return w.stats;
}

void transcript_writer_pause(bool paused) {
    TranscriptWriter& w = writer();
    std::lock_guard<std::mutex> lk(w.mu);
    w.paused = paused;
    w.work.notify_all();
}

bool has_transcript(const std::string& id) {
    if (known_sensitive(id)) {
        erase_cached_transcript(id);
        return false;
    }
    {
        TranscriptWriter& w = writer();
        std::lock_guard<std::mutex> lk(w.mu);
        if (w.pending.find(id) != w.pending.end()) return true;
        if (w.inflight && w.inflightId == id) return true;
    }
    const std::string path = transcript_file(id);
    if (path.empty()) return false;
    std::error_code ec;
    return fs::is_regular_file(path, ec);
}

std::optional<Session> load_transcript(const std::string& id) {
    if (known_sensitive(id)) {
        erase_cached_transcript(id);
        return std::nullopt;
    }
    // A snapshot handed to the writer is newer than any file.
    {
        TranscriptWriter& w = writer();
        std::lock_guard<std::mutex> lk(w.mu);
        if (auto it = w.pending.find(id); it != w.pending.end()) return it->second.session;
        if (w.inflight && w.inflightId == id) return *w.inflight;
    }
    const std::string path = transcript_file(id);
    if (path.empty()) return std::nullopt;
    std::ifstream in(path);
    if (!in.good()) return std::nullopt;
    try {
        json doc;
        in >> doc;
        if (!doc.contains("summary")) return std::nullopt;
        Session s;
        s.summary = summary_from_json(doc["summary"]);
        if (session_admission(s.summary) == Admission::Refused) {
            erase_cached_transcript(id);
            return std::nullopt;
        }
        if (doc.contains("messages") && doc["messages"].is_array())
            for (const auto& e : doc["messages"])
                s.messages.push_back(message_from_json(e));
        if (doc.contains("sub_agents") && doc["sub_agents"].is_array())
            for (const auto& e : doc["sub_agents"])
                s.sub_agents.push_back(subagent_from_json(e));
        if (doc.contains("plan")) s.plan = plan_from_json(doc["plan"]);
        if (doc.contains("goal")) s.goal = goal_from_json(doc["goal"]);
        // Absent in files written before this was saved; false matches how
        // they behaved, and the next fetch replaces them anyway.
        if (doc.contains("has_more_older") && doc["has_more_older"].is_boolean())
            s.has_more_older = doc["has_more_older"].get<bool>();
        return s;
    } catch (...) {
        return std::nullopt;
    }
}

// ---- owned durable export (local-first idea #4) --------------------------
std::string export_dir() {
    const char* home = std::getenv("HOME");
    if (!home || !*home) return "";
    return (fs::path(home) / product_branding::kStorageName / "threads").string();
}

namespace {
const char* role_word(Role r) {
    switch (r) {
        case Role::User: return "You";
        case Role::Assistant: return product_branding::kAppName;
        case Role::System: return "System";
        case Role::Tool: return "Tool";
    }
    return product_branding::kAppName;
}
// A filesystem-safe slug from a title (letters/digits/dash/underscore only).
std::string slugify(const std::string& s, const std::string& fallback) {
    std::string out;
    for (char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9'))
            out += c;
        else if (c == ' ' || c == '-' || c == '_')
            out += '-';
        // else drop
    }
    while (out.size() > 1 && out.back() == '-') out.pop_back();
    if (out.empty()) out = fallback;
    if (out.size() > 80) out = out.substr(0, 80);
    return out;
}
}  // namespace

namespace {
ExportTally g_last_export_tally;
}

ExportTally last_export_tally() { return g_last_export_tally; }

int export_all_markdown() { return export_all_markdown(export_dir()); }

int export_all_markdown(const std::string& dst) {
    g_last_export_tally = ExportTally{};
    const std::string src = cache_dir();
    if (src.empty() || dst.empty()) return 0;
    std::error_code ec;
    fs::create_directories(dst, ec);
    if (ec) return 0;
    int written = 0;
    std::vector<std::string> refused;
    for (fs::directory_iterator it(src, ec), end; !ec && it != end;
         it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.rfind("tx_", 0) != 0 || name.size() <= 5 ||
            name.substr(name.size() - 5) != ".json")
            continue;
        // Load the transcript JSON directly (id is embedded in the summary).
        std::ifstream in(it->path());
        if (!in.good()) continue;
        Session s;
        try {
            json doc;
            in >> doc;
            if (!doc.contains("summary")) continue;
            s.summary = summary_from_json(doc["summary"]);
            // Export reads the directory directly, so it asks the same
            // question the loader does rather than trusting the file.
            if (session_admission(s.summary) == Admission::Refused) {
                refused.push_back(s.summary.id);
                continue;
            }
            if (doc.contains("messages") && doc["messages"].is_array())
                for (const auto& e : doc["messages"])
                    s.messages.push_back(message_from_json(e));
            if (doc.contains("has_more_older") && doc["has_more_older"].is_boolean())
                s.has_more_older = doc["has_more_older"].get<bool>();
        } catch (...) {
            continue;
        }
        // Render Markdown.
        std::string md = "# " + (s.summary.title.empty() ? s.summary.id
                                                          : s.summary.title) +
                         "\n\n";
        md += hanabi::api::transcript_export::markdown_provenance(
            hanabi::api::transcript_export::Header{s.summary.id, s.summary.title, !s.has_more_older, {}, {}});
        for (const auto& m : s.messages) {
            md += "**" + std::string(role_word(m.role)) + "**\n\n";
            md += m.text;
            md += "\n\n";
            if (!m.tool_result.empty())
                md += "```\n" + m.tool_result + "\n```\n\n";
        }
        const std::string slug = slugify(s.summary.title, s.summary.id);
        std::ofstream out(fs::path(dst) / (slug + ".md"), std::ios::trunc);
        if (out.good()) {
            out << md;
            ++written;
            ++g_last_export_tally.markdown;
        }
        hanabi::api::transcript_export::Document structured;
        switch (hanabi::api::transcript_export::build(s, structured)) {
            case hanabi::api::transcript_export::Outcome::RefusedSeqOrder:
                ++g_last_export_tally.refused_seq;
                break;
            case hanabi::api::transcript_export::Outcome::Empty:
                break;
            case hanabi::api::transcript_export::Outcome::Written: {
                std::ofstream js(fs::path(dst) / (slug + ".json"), std::ios::trunc);
                std::ofstream jl(fs::path(dst) / (slug + ".jsonl"), std::ios::trunc);
                if (js.good() && jl.good()) {
                    js << hanabi::api::transcript_export::to_json(structured);
                    jl << hanabi::api::transcript_export::to_jsonl(structured);
                    ++g_last_export_tally.structured;
                    if (!structured.header.complete) ++g_last_export_tally.incomplete;
                }
                break;
            }
        }
    }
    for (const auto& id : refused) erase_cached_transcript(id);
    return written;
}

// ---- search digests (see disk_cache.h) -------------------------------------

namespace {

struct DigestStore {
    std::mutex mu;
    std::string dir;
    std::unordered_map<std::string, SearchDigestMark> marks;
    bool loaded = false;
};
DigestStore& digest_store() {
    static auto* store = new DigestStore;
    return *store;
}
std::string digest_file(const std::string& id) {
    const std::string dir = cache_dir();
    return dir.empty() ? "" : (fs::path(dir) / ("search_" + safe_name(id) + ".txt")).string();
}
std::string digest_manifest(const std::string& dir) {
    return dir.empty() ? "" : (fs::path(dir) / "search_digests.log").string();
}

// The lock is held. The manifest is one line a record, last line wins, so
// recording a session is an append rather than a rewrite of every mark
// the cache holds. It compacts itself on load once the lines outgrow the
// marks by enough to matter.
void load_digests_locked(DigestStore& store) {
    const std::string dir = cache_dir();
    if (store.loaded && store.dir == dir) return;
    store.dir = dir;
    store.marks.clear();
    store.loaded = true;
    if (dir.empty()) return;
    std::ifstream in(digest_manifest(dir));
    std::string line;
    std::size_t lines = 0;
    while (std::getline(in, line)) {
        ++lines;
        const json entry = json::parse(line, nullptr, false);
        if (entry.is_discarded() || !entry.is_object()) continue;
        const std::string id = entry.value("id", "");
        if (id.empty()) continue;
        if (entry.value("gone", false)) { store.marks.erase(id); continue; }
        store.marks[id] = SearchDigestMark{entry.value("cursor", std::uint64_t{0}),
                                           entry.value("head", std::int64_t{0})};
    }
    if (lines > store.marks.size() * 2 + 1000 && ensure_dir(dir)) {
        std::string out;
        for (const auto& [id, mark] : store.marks)
            out += json{{"id", id}, {"cursor", mark.cursor}, {"head", mark.head_seq}}.dump() + "\n";
        write_file(digest_manifest(dir), out);
    }
}

void append_digest_line_locked(DigestStore& store, const json& entry) {
    if (store.dir.empty() || !ensure_dir(store.dir)) return;
    std::ofstream out(digest_manifest(store.dir), std::ios::app);
    out << entry.dump() << '\n';
}

}  // namespace

std::unordered_map<std::string, SearchDigestMark> search_digest_marks() {
    DigestStore& store = digest_store();
    std::lock_guard<std::mutex> lk(store.mu);
    load_digests_locked(store);
    return store.marks;
}

bool search_digest_current(const std::string& id, std::int64_t head_seq) {
    DigestStore& store = digest_store();
    std::lock_guard<std::mutex> lk(store.mu);
    load_digests_locked(store);
    const auto it = store.marks.find(id);
    return it != store.marks.end() && it->second.head_seq >= head_seq;
}

std::uint64_t search_digest_cursor(const std::string& id) {
    DigestStore& store = digest_store();
    std::lock_guard<std::mutex> lk(store.mu);
    load_digests_locked(store);
    const auto it = store.marks.find(id);
    return it == store.marks.end() ? 0 : it->second.cursor;
}

bool record_search_digest(const SessionSummary& session, const std::string& text,
                          std::uint64_t cursor, std::int64_t head_seq) {
    if (session_admission(session) == Admission::Refused) {
        erase_cached_transcript(session.id);
        return false;
    }
    DigestStore& store = digest_store();
    std::lock_guard<std::mutex> lk(store.mu);
    load_digests_locked(store);
    if (store.dir.empty() || !ensure_dir(store.dir)) return false;
    if (!text.empty()) {
        std::ofstream out(digest_file(session.id), std::ios::app);
        if (!out.good()) return false;
        out << text;
        if (text.back() != '\n') out << '\n';
        note_cache_bytes_written(text.size());
    }
    store.marks[session.id] = SearchDigestMark{cursor, head_seq};
    append_digest_line_locked(
        store, json{{"id", session.id}, {"cursor", cursor}, {"head", head_seq}});
    invalidate_content_index();
    return true;
}

std::optional<std::string> load_search_digest(const std::string& id) {
    if (known_sensitive(id)) return std::nullopt;
    {
        DigestStore& store = digest_store();
        std::lock_guard<std::mutex> lk(store.mu);
        load_digests_locked(store);
        if (store.marks.count(id) == 0) return std::nullopt;
    }
    std::ifstream in(digest_file(id));
    if (!in.good()) return std::nullopt;
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

bool scan_search_digest(const std::string& id,
                        const std::function<bool(const std::string&)>& visit) {
    if (known_sensitive(id)) return false;
    {
        DigestStore& store = digest_store();
        std::lock_guard<std::mutex> lk(store.mu);
        load_digests_locked(store);
        if (store.marks.count(id) == 0) return false;
    }
    std::ifstream in(digest_file(id));
    if (!in.good()) return false;
    std::string line;
    while (std::getline(in, line))
        if (!line.empty() && !visit(line)) break;
    return true;
}

std::unordered_set<std::string> transcripts_present(
    const std::vector<std::string_view>& ids) {
    std::unordered_set<std::string> out;
    const std::string dir = cache_dir();
    if (dir.empty() || ids.empty()) return out;
    // The directory is the small side. This used to index the catalog
    // instead -- a hash map with a copy of every id, rebuilt on every
    // search sync, which a live feed asks for about once a second.
    struct Hash {
        using is_transparent = void;
        std::size_t operator()(std::string_view s) const {
            return std::hash<std::string_view>{}(s);
        }
    };
    std::unordered_set<std::string, Hash, std::equal_to<>> present;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind("tx_", 0) != 0 || name.size() < 8 ||
            name.substr(name.size() - 5) != ".json")
            continue;
        present.insert(name.substr(3, name.size() - 8));
    }
    if (present.empty()) return out;
    for (const std::string_view id : ids) {
        // Ordinary ids are already filename-safe; only an odd one pays
        // for safe_name's copy.
        const bool safe = id.size() <= 120 && !id.empty() &&
            std::all_of(id.begin(), id.end(), [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                       (c >= '0' && c <= '9') || c == '-' || c == '_';
            });
        if (safe ? present.count(id) != 0
                 : present.count(safe_name(std::string(id))) != 0)
            out.emplace(id);
    }
    return out;
}

std::unordered_set<std::string> transcripts_present(
    const std::vector<std::string>& ids) {
    std::vector<std::string_view> views(ids.begin(), ids.end());
    return transcripts_present(views);
}

std::unordered_set<std::string> transcript_ids() {
    std::unordered_set<std::string> out;
    const std::string dir = cache_dir();
    if (dir.empty()) return out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind("tx_", 0) == 0 && name.size() >= 8 &&
            name.substr(name.size() - 5) == ".json")
            out.insert(name.substr(3, name.size() - 8));
    }
    return out;
}

void erase_search_digest(const std::string& id) {
    DigestStore& store = digest_store();
    {
        std::lock_guard<std::mutex> lk(store.mu);
        load_digests_locked(store);
        if (store.marks.erase(id) != 0)
            append_digest_line_locked(store, json{{"id", id}, {"gone", true}});
    }
    const std::string path = digest_file(id);
    if (!path.empty()) {
        std::error_code ec;
        fs::remove(path, ec);
    }
}

// ---- local full-text search (local-first idea #3) -----------------------

// The answer, remembered, because the caller asks this EVERY FRAME.
//
// The sidebar's filter calls content_matches for every session whose title did
// not already match, on every frame a query is live. The body below opens a
// file, reads it whole, lowercases every byte of it and scans it. At a
// 2020-session catalog that was two thousand file opens per frame -- and it
// stays two thousand when nothing is cached, because a failed open is still a
// syscall. Nobody noticed because the mock catalog had twenty rows in it and a
// person types for a second and then stops, and the frames after they stop are
// most of the frames.
//
// Two things make the memo cheap AND correct:
//
//   * The key is the whole question -- (id, query) -- so a remembered answer
//     cannot be a wrong answer for a different one.
//   * The map is dropped when the CORPUS changes, which is exactly when a
//     transcript is written, wiped or trimmed. Those three bump a generation
//     counter and the memo checks it. Nothing else can change what a
//     transcript file says.
//
// And typing gets cheaper as you type. If the new query CONTAINS the old one
// as a substring, then any file that did not contain the old cannot contain
// the new -- so every `false` from the previous query is still `false` and
// only the previous `true`s need re-reading. Narrowing a search re-reads the
// hits, not the catalog.
namespace {
std::atomic<std::uint64_t> g_corpus_gen{0};  // bumped when any transcript file changes (the writer thread too)
std::string g_match_query;        // the query g_match_cache holds answers for
std::uint64_t g_match_gen = 0;    // the generation those answers were taken at
std::unordered_map<std::string, bool> g_match_cache;

bool scan_digest(const std::string& id, const std::string& lowerQuery);

// Does `id`'s cached transcript contain `lowerQuery`? The uncached body.
bool scan_transcript(const std::string& id, const std::string& lowerQuery) {
    const std::string path = transcript_file(id);
    if (path.empty()) return false;
    std::ifstream in(path);
    if (!in.good()) return scan_digest(id, lowerQuery);
    // Search the message TEXT, not the document.
    //
    // This used to lowercase the whole file and call find() on it, with the
    // comment "message bodies and tool output are all in there". Half of that
    // was wrong and the other half was the bug. Tool output is not in there —
    // to_json(const Message&) writes {id, role, kind, text, created_at,
    // subtitle, tool_status} and nothing else. And the field names ARE in
    // there, so `state`, `tag`, `preview`, `folder`, `subtitle`, `version`,
    // `messages`, `has_more_older` and every session id matched every thread
    // that had ever been cached. Title matching runs first, so the false hit
    // only fired once the title had missed — which is precisely when it reads
    // as a legitimate deep hit (docs/SEARCH.md S3).
    //
    // json_field_contains looks inside the values of `text` and nowhere else,
    // in one pass over the same bytes this was already reading, so the memo
    // above absorbs the same cost it always did.
    const std::string blob((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    if (hanabi::search::json_field_contains(blob, "text", lowerQuery))
        return true;
    return scan_digest(id, lowerQuery);
}

// The backfill's words, for a thread whose transcript this Mac does not
// hold (or holds only the tail of). Plain text, folded in place.
bool scan_digest(const std::string& id, const std::string& lowerQuery) {
    const auto raw = load_search_digest(id);
    if (!raw) return false;
    // The words, not the tags: a digest line now says what it is, and
    // searching "tool" must not match every thread that ever ran one.
    std::string joined;
    for (const auto& line : hanabi::search::decode_digest(*raw)) {
        if (!joined.empty()) joined += '\n';
        joined += line.text;
    }
    const std::optional<std::string> text = joined;
    if (text->size() < lowerQuery.size()) return false;
    const auto lower = [](unsigned char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<unsigned char>(c - 'A' + 'a') : c;
    };
    for (std::size_t i = 0; i + lowerQuery.size() <= text->size(); ++i) {
        std::size_t j = 0;
        while (j < lowerQuery.size() &&
               lower(static_cast<unsigned char>((*text)[i + j])) ==
                   static_cast<unsigned char>(lowerQuery[j]))
            ++j;
        if (j == lowerQuery.size()) return true;
    }
    return false;
}
}  // namespace

void invalidate_content_index() { g_corpus_gen.fetch_add(1); }
std::uint64_t content_generation() { return g_corpus_gen.load(); }

bool content_matches(const std::string& id, const std::string& lowerQuery) {
    if (lowerQuery.empty()) return false;
    // Before the memo, so an answer remembered before the refusal cannot
    // outlive it.
    if (known_sensitive(id)) {
        erase_cached_transcript(id);
        return false;
    }

    const std::uint64_t gen = g_corpus_gen.load();
    if (lowerQuery != g_match_query || gen != g_match_gen) {
        const bool narrowing = gen == g_match_gen &&
                               !g_match_query.empty() &&
                               lowerQuery.find(g_match_query) !=
                                   std::string::npos;
        if (narrowing) {
            // Keep the misses (still misses), re-ask the hits.
            for (auto it = g_match_cache.begin();
                 it != g_match_cache.end();) {
                if (it->second) it = g_match_cache.erase(it);
                else ++it;
            }
        } else {
            g_match_cache.clear();
        }
        g_match_query = lowerQuery;
        g_match_gen = gen;
    }

    if (auto it = g_match_cache.find(id); it != g_match_cache.end())
        return it->second;
    const bool hit = scan_transcript(id, lowerQuery);
    g_match_cache.emplace(id, hit);
    return hit;
}

namespace {
// True for a file this cache owns (sessions.json or a tx_*.json transcript).
// Used to bound total_bytes()/wipe_all() to OUR files, never anything else a
// user might have dropped in the dir.
bool is_cache_file(const std::string& name) {
    if (name == "sessions.json" || name == "search_digests.log") return true;
    if (name.rfind("search_", 0) == 0 && name.size() > 4 &&
        name.substr(name.size() - 4) == ".txt")
        return true;
    return name.rfind("tx_", 0) == 0 && name.size() > 5 &&
           name.substr(name.size() - 5) == ".json";
}

constexpr const char* kArtifactDir = "artifacts";

std::vector<fs::path> artifact_files(const std::string& root) {
    std::vector<fs::path> out;
    std::error_code ec;
    const fs::path dir = fs::path(root) / kArtifactDir;
    if (!fs::exists(dir, ec)) return out;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec))
        if (it->is_regular_file(ec)) out.push_back(it->path());
    return out;
}
}  // namespace

std::string artifact_path(const std::string& id, const std::string& version,
                          const std::string& file, const std::string& extension) {
    const std::string root = cache_dir();
    if (root.empty() || id.empty()) return "";
    const fs::path dir = fs::path(root) / kArtifactDir;
    if (!ensure_dir(dir.string())) return "";
    const std::string stem = fs::path(file).stem().string();
    std::string name = safe_name(id) + "-" + safe_name(version);
    if (!stem.empty()) name += "-" + safe_name(stem);
    return (dir / (name + extension)).string();
}

bool store_artifact(const std::string& path, const std::string& bytes) {
    if (path.empty()) return false;
    if (bytes.size() > kArtifactMaxBytes) return false;
    const fs::path target(path);
    std::error_code ec;
    if (fs::weakly_canonical(target.parent_path(), ec).filename() != kArtifactDir)
        return false;
    const std::string temp = path + ".tmp";
    FILE* f = std::fopen(temp.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    std::fclose(f);
    if (!ok || std::rename(temp.c_str(), path.c_str()) != 0) {
        std::remove(temp.c_str());
        return false;
    }
    note_cache_bytes_written(bytes.size());
    return true;
}

std::uint64_t total_bytes() {
    const std::string dir = cache_dir();
    if (dir.empty()) return 0;
    std::error_code ec;
    if (!fs::exists(dir, ec)) return 0;
    std::uint64_t total = 0;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const auto parent = it->path().parent_path().filename();
        const bool retained = parent == "attachments" || parent == kArtifactDir;
        if (!retained && !is_cache_file(it->path().filename().string())) continue;
        std::error_code sz;
        auto n = fs::file_size(it->path(), sz);
        if (!sz) total += static_cast<std::uint64_t>(n);
    }
    return total;
}

std::uint64_t epoch() {
    return g_epoch.load(std::memory_order_relaxed);
}

WipeResult wipe_all_report() {
    discard_transcript_writes();  // a queued write must not resurrect what is cleared
    discard_session_writes();
    {
        DigestStore& store = digest_store();
        std::lock_guard<std::mutex> lk(store.mu);
        store.marks.clear();
        store.loaded = true;
        store.dir = cache_dir();
    }
    g_epoch.fetch_add(1, std::memory_order_relaxed);
    invalidate_content_index();  // the corpus changed under the search memo
    const std::uint64_t before = total_bytes();
    const std::string dir = cache_dir();
    if (dir.empty()) return WipeResult{0, 0, before};
    std::error_code ec;
    if (!fs::exists(dir, ec)) return WipeResult{0, 0, before};
    // Collect first, then delete — deleting during iteration is undefined.
    std::vector<fs::path> victims;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        if (is_cache_file(it->path().filename().string()))
            victims.push_back(it->path());
    }
    for (fs::path& p : artifact_files(dir)) victims.push_back(std::move(p));
    std::size_t removed = 0;
    for (const auto& p : victims) {
        std::error_code rm;
        if (fs::remove(p, rm) && !rm) ++removed;
    }
    invalidate_cache_size_estimate();
    const std::uint64_t after = total_bytes();
    return WipeResult{removed, before > after ? before - after : 0, after};
}

std::size_t wipe_all() { return wipe_all_report().files_removed; }

// ---- crash-safe draft / queue persistence --------------------------------
// A single drafts.json in the active namespace holds every key's in-progress
// draft + unsent queue:
//   { "version": 1, "drafts": { "<key>": { "text": "...",
//                                            "queue": ["p1", "p2"] }, ... } }
// It is DELIBERATELY not an is_cache_file() (above): a settings "clear cache"
// reclaims transcript disk but must NOT throw away work the user is mid-typing,
// so drafts.json survives wipe_all()/trim_to_cap(). It's cleared per-key via
// clear_draft() when a draft is actually sent.
namespace {
std::string drafts_file() {
    const std::string dir = cache_dir();
    return dir.empty() ? "" : (fs::path(dir) / "drafts.json").string();
}

struct DraftWriter {
    std::mutex mu;
    std::condition_variable work;
    std::condition_variable idle;
    std::deque<std::pair<std::string, std::function<void()>>> queue;
    bool busy = false;
    bool started = false;
};
DraftWriter& draft_writer() {
    static auto* w = new DraftWriter;
    return *w;
}
thread_local bool in_draft_writer = false;
std::mutex& drafts_file_mu() {
    static auto* m = new std::mutex;
    return *m;
}
void draft_writer_loop() {
    in_draft_writer = true;
    DraftWriter& w = draft_writer();
    std::unique_lock<std::mutex> lk(w.mu);
    for (;;) {
        w.work.wait(lk, [&] { return !w.queue.empty(); });
        auto job = std::move(w.queue.front());
        w.queue.pop_front();
        w.busy = true;
        lk.unlock();
        job.second();
        lk.lock();
        w.busy = false;
        if (w.queue.empty()) w.idle.notify_all();
    }
}
void enqueue_draft_write(std::string coalesce, std::function<void()> run) {
    DraftWriter& w = draft_writer();
    std::lock_guard<std::mutex> lk(w.mu);
    if (!w.started) {
        w.started = true;
        std::thread(draft_writer_loop).detach();
        std::atexit([] { flush_draft_writes(); });
    }
    if (!coalesce.empty())
        std::erase_if(w.queue,
                      [&](const auto& q) { return q.first == coalesce; });
    w.queue.emplace_back(std::move(coalesce), std::move(run));
    w.work.notify_one();
}

json load_drafts_doc_unflushed() {
    const std::string path = drafts_file();
    if (path.empty()) return json::object();
    std::ifstream in(path);
    if (!in.good()) return json::object();
    try {
        json doc;
        in >> doc;
        if (doc.is_object() && doc.contains("drafts") &&
            doc["drafts"].is_object()) {
            api::draft_key::migrate_legacy(doc["drafts"]);
            return doc;
        }
    } catch (...) {
    }
    return json::object();
}
json load_drafts_doc() {
    // A read never sees a file older than a write already asked for.
    if (!in_draft_writer) flush_draft_writes();
    return load_drafts_doc_unflushed();
}

// Read-modify-write the per-key entry, then rewrite drafts.json atomically.
// mutate() receives the key's entry object (created if absent) to edit; after
// it runs, an entry with neither text nor a non-empty queue is dropped so the
// file stays tidy (empty drafts leave no residue).
template <typename Fn>
void update_draft_entry(const std::string& key, Fn&& mutate) {
    if (!in_draft_writer) flush_draft_writes();
    std::lock_guard<std::mutex> file_lock(drafts_file_mu());
    if (!ensure_dir(cache_dir())) return;
    // Not load_drafts_doc(): flushing while holding the file lock would
    // wait on a writer job that's waiting for that same lock.
    json doc = load_drafts_doc_unflushed();
    if (!doc.contains("drafts") || !doc["drafts"].is_object())
        doc["drafts"] = json::object();
    json& entry = doc["drafts"][key];
    if (!entry.is_object()) entry = json::object();
    mutate(entry);
    // Prune an empty entry (no text and no queued prompts).
    const bool hasText =
        entry.contains("text") && entry["text"].is_string() &&
        !entry["text"].get<std::string>().empty();
    const bool hasQueue = entry.contains("queue") &&
                          entry["queue"].is_array() &&
                          !entry["queue"].empty();
    const bool hasAttachments = entry.contains("attachments") &&
                                entry["attachments"].is_array() &&
                                !entry["attachments"].empty();
    const bool hasOutbox = entry.contains("outbox") &&
                           entry["outbox"].is_array() &&
                           !entry["outbox"].empty();
    const bool hasHeld = entry.contains("held_edit") && entry["held_edit"].is_object();
    if (!hasText && !hasQueue && !hasAttachments && !hasOutbox && !hasHeld)
        doc["drafts"].erase(key);
    doc["version"] = 1;
    write_file(drafts_file(), doc.dump());
}
}  // namespace

void save_draft_state(const std::string& key, const Draft& draft) {
    update_draft_entry(key, [&](json& entry) {
        entry["text"] = draft.text;
        json values = json::array();
        for (const auto& attachment : draft.attachments)
            values.push_back(to_json(attachment));
        entry["attachments"] = std::move(values);
    });
}

Draft load_draft_state(const std::string& key) {
    Draft draft;
    const json doc = load_drafts_doc();
    if (!doc.contains("drafts") || !doc["drafts"].is_object()) return draft;
    const auto& drafts = doc["drafts"];
    if (!drafts.contains(key) || !drafts[key].is_object()) return draft;
    const auto& entry = drafts[key];
    draft.text = entry.value("text", "");
    if (entry.contains("attachments") && entry["attachments"].is_array())
        for (const auto& value : entry["attachments"]) {
            Attachment attachment = attachment_from_json(value);
            if (!attachment.path.empty() && !attachment.name.empty())
                draft.attachments.push_back(std::move(attachment));
        }
    return draft;
}

void save_draft(const std::string& key, const std::string& text) {
    update_draft_entry(key, [&](json& e) { e["text"] = text; });
}

std::string load_draft(const std::string& key) {
    json doc = load_drafts_doc();
    if (!doc.contains("drafts") || !doc["drafts"].is_object())
        return "";
    const auto& drafts = doc["drafts"];
    if (!drafts.contains(key) || !drafts[key].is_object()) return "";
    return drafts[key].value("text", "");
}

void save_queue(const std::string& key,
                const std::vector<std::string>& prompts) {
    update_draft_entry(key, [&](json& e) {
        json arr = json::array();
        for (const auto& p : prompts) arr.push_back(p);
        e["queue"] = std::move(arr);
    });
}

void save_held_edit(const HeldQueuedEdit& edit) {
    if (edit.session_id.empty()) return;
    update_draft_entry(edit.session_id, [&](json& e) {
        e["held_edit"] = {{"input", edit.input},
                          {"original", edit.original},
                          {"apply", apply_wire(edit.apply)},
                          {"stashed_draft", edit.stashed_draft},
                          {"already_read", edit.already_read}};
    });
}
std::optional<HeldQueuedEdit> load_held_edit(const std::string& session_id) {
    const json doc = load_drafts_doc();
    if (!doc.contains("drafts") || !doc["drafts"].is_object()) return std::nullopt;
    const auto& drafts = doc["drafts"];
    if (!drafts.contains(session_id) || !drafts[session_id].is_object()) return std::nullopt;
    const auto& e = drafts[session_id];
    if (!e.contains("held_edit") || !e["held_edit"].is_object()) return std::nullopt;
    const auto& h = e["held_edit"];
    HeldQueuedEdit out;
    out.session_id = session_id;
    out.input = h.value("input", std::uint64_t{0});
    out.original = h.value("original", "");
    out.apply = apply_from_wire(h.value("apply", ""));
    out.stashed_draft = h.value("stashed_draft", "");
    out.already_read = h.value("already_read", false);
    if (out.input == 0) return std::nullopt;
    return out;
}
void clear_held_edit(const std::string& session_id) {
    update_draft_entry(session_id, [](json& e) { e.erase("held_edit"); });
}

std::vector<std::string> load_queue(const std::string& key) {
    std::vector<std::string> out;
    json doc = load_drafts_doc();
    if (!doc.contains("drafts") || !doc["drafts"].is_object()) return out;
    const auto& drafts = doc["drafts"];
    if (!drafts.contains(key) || !drafts[key].is_object()) return out;
    const auto& e = drafts[key];
    if (e.contains("queue") && e["queue"].is_array())
        for (const auto& p : e["queue"])
            if (p.is_string()) out.push_back(p.get<std::string>());
    return out;
}

void clear_draft(const std::string& key) {
    const std::string path = drafts_file();
    if (path.empty()) return;
    json doc = load_drafts_doc();
    if (!doc.contains("drafts") || !doc["drafts"].is_object()) return;
    if (!doc["drafts"].contains(key)) return;
    doc["drafts"].erase(key);
    doc["version"] = 1;
    write_file(path, doc.dump());
}

// ---- local-first outbox --------------------------------------------------
// Reuses the per-key queue store under an "ob:" key namespace so an outbox
// entry never collides with a session's composer draft-queue. Crash-safe: the
// prompt is persisted before the network send and removed on server confirm.
namespace {
std::string outbox_key(const std::string& id) { return "ob:" + id; }
}  // namespace

void outbox_add(const std::string& id, const std::string& prompt) {
    if (prompt.empty()) return;
    auto v = load_queue(outbox_key(id));
    v.push_back(prompt);
    save_queue(outbox_key(id), v);
}

void outbox_remove(const std::string& id, const std::string& prompt) {
    auto v = load_queue(outbox_key(id));
    for (auto it = v.begin(); it != v.end(); ++it) {
        if (*it == prompt) {
            v.erase(it);
            break;  // remove only the first match
        }
    }
    save_queue(outbox_key(id), v);
}

std::vector<std::string> outbox_list(const std::string& id) {
    std::vector<std::string> out;
    for (const auto& message : outbox_messages(id))
        out.push_back(message.text);
    return out;
}

void outbox_add(const std::string& id, const OutgoingMessage& message) {
    if (message.text.empty() || message.local_id.empty()) return;
    update_draft_entry(outbox_key(id), [&](json& entry) {
        if (!entry.contains("outbox") || !entry["outbox"].is_array())
            entry["outbox"] = json::array();
        for (auto& value : entry["outbox"]) {
            if (!value.is_object() ||
                value.value("local_id", "") != message.local_id)
                continue;
            value = to_json(message);
            return;
        }
        entry["outbox"].push_back(to_json(message));
    });
}

void outbox_begin_delivery(const std::string& id,
                           OutgoingMessage& message) {
    attachments::mark_delivery_started(message);
    outbox_add(id, message);
}

void outbox_remove_message(const std::string& id,
                           const std::string& local_id) {
    update_draft_entry(outbox_key(id), [&](json& entry) {
        if (local_id.rfind("legacy-" + id + "-", 0) == 0 &&
            entry.contains("queue") && entry["queue"].is_array()) {
            const std::string raw = local_id.substr(id.size() + 8);
            char* end = nullptr;
            const unsigned long index = std::strtoul(raw.c_str(), &end, 10);
            if (end != raw.c_str() && *end == '\0' && index < entry["queue"].size())
                entry["queue"].erase(entry["queue"].begin() +
                                     static_cast<std::ptrdiff_t>(index));
            return;
        }
        if (!entry.contains("outbox") || !entry["outbox"].is_array()) return;
        auto& values = entry["outbox"];
        for (auto it = values.begin(); it != values.end(); ++it) {
            if (it->is_object() && it->value("local_id", "") == local_id) {
                values.erase(it);
                return;
            }
        }
    });
}

void flush_draft_writes() {
    if (in_draft_writer) return;
    DraftWriter& w = draft_writer();
    std::unique_lock<std::mutex> lk(w.mu);
    w.idle.wait(lk, [&] { return w.queue.empty() && !w.busy; });
}
void save_draft_state_async(const std::string& key, const Draft& draft) {
    enqueue_draft_write("draft:" + key,
                        [key, draft] { save_draft_state(key, draft); });
}
void outbox_add_async(const std::string& id, const OutgoingMessage& message) {
    enqueue_draft_write("", [id, message] { outbox_add(id, message); });
}
void outbox_begin_delivery_async(const std::string& id,
                                 OutgoingMessage& message) {
    attachments::mark_delivery_started(message);
    outbox_add_async(id, message);
}
void outbox_remove_message_async(const std::string& id,
                                 const std::string& local_id) {
    enqueue_draft_write(
        "", [id, local_id] { outbox_remove_message(id, local_id); });
}

std::vector<OutgoingMessage> outbox_messages(const std::string& id) {
    std::vector<OutgoingMessage> out;
    const json doc = load_drafts_doc();
    if (!doc.contains("drafts") || !doc["drafts"].is_object()) return out;
    const auto& drafts = doc["drafts"];
    const std::string key = outbox_key(id);
    if (!drafts.contains(key) || !drafts[key].is_object()) return out;
    const auto& entry = drafts[key];
    if (entry.contains("outbox") && entry["outbox"].is_array())
        for (const auto& value : entry["outbox"]) {
            OutgoingMessage message = outgoing_from_json(value);
            if (!message.local_id.empty() && !message.text.empty())
                out.push_back(std::move(message));
        }
    if (entry.contains("queue") && entry["queue"].is_array()) {
        std::size_t index = 0;
        for (const auto& value : entry["queue"]) {
            if (value.is_string() && !value.get<std::string>().empty()) {
                OutgoingMessage message;
                message.local_id = "legacy-" + id + "-" + std::to_string(index);
                message.text = value.get<std::string>();
                out.push_back(std::move(message));
            }
            ++index;
        }
    }
    return out;
}

std::vector<std::string> outbox_sessions() {
    std::vector<std::string> out;
    json doc = load_drafts_doc();
    if (!doc.contains("drafts") || !doc["drafts"].is_object()) return out;
    const std::string prefix = outbox_key("");
    for (const auto& [key, entry] : doc["drafts"].items()) {
        if (key.compare(0, prefix.size(), prefix) != 0) continue;
        if (!entry.is_object()) continue;
        const bool legacy = entry.contains("queue") && entry["queue"].is_array() &&
                            !entry["queue"].empty();
        const bool current = entry.contains("outbox") &&
                             entry["outbox"].is_array() &&
                             !entry["outbox"].empty();
        if (!legacy && !current) continue;
        out.push_back(key.substr(prefix.size()));
    }
    // The JSON object's iteration order is the library's, not the user's.
    // Sorting makes a restore deterministic, which is what lets a test assert
    // on it and what stops the retry order changing between two launches that
    // hold the same work.
    std::sort(out.begin(), out.end());
    return out;
}

// ---- cache cap / eviction (feature #C) -----------------------------------
void touch_transcript(const std::string& id) {
    if (known_sensitive(id)) {
        erase_cached_transcript(id);
        return;
    }
    const std::string path = transcript_file(id);
    if (path.empty()) return;
    std::error_code ec;
    if (!fs::exists(path, ec)) return;
    // Bump mtime to "now" without rewriting the file, so LRU eviction can order
    // by last-opened. (last_write_time takes a file_clock time_point.)
    fs::last_write_time(path, fs::file_time_type::clock::now(), ec);
}

namespace {
// One transcript file on disk, with the metadata eviction needs.
struct TxEntry {
    fs::path path;
    std::uint64_t size = 0;
    fs::file_time_type mtime{};  // last-opened proxy (see touch_transcript)
    bool archived = false;       // evict archived first
    std::size_t msg_count = 0;   // to decide trim-vs-delete
};

// Peek a transcript file's summary.state + message count WITHOUT fully
// materializing the Session (we only need archived-ness and how many messages
// there are). Best-effort: a parse failure returns {false, 0}.
std::pair<bool, std::size_t> peek_archived_and_count(const fs::path& p) {
    std::ifstream in(p);
    if (!in.good()) return {false, 0};
    try {
        json doc;
        in >> doc;
        bool archived = false;
        if (doc.contains("summary") && doc["summary"].is_object()) {
            const int st = doc["summary"].value(
                "state", static_cast<int>(ThreadState::Unknown));
            archived = (st == static_cast<int>(ThreadState::Archived)) ||
                       doc["summary"].value("server_archived_at_ms",
                                            (int64_t)0) > 0;
        }
        std::size_t n = 0;
        if (doc.contains("messages") && doc["messages"].is_array())
            n = doc["messages"].size();
        return {archived, n};
    } catch (...) {
        return {false, 0};
    }
}

// Rewrite a transcript file keeping only its NEWEST keep_tail messages (tail),
// preserving summary + sub_agents. Returns true on success. Messages are stored
// oldest→newest (append order), so the tail is the last keep_tail entries.
bool trim_transcript_file(const fs::path& p, std::size_t keep_tail) {
    std::ifstream in(p);
    if (!in.good()) return false;
    json doc;
    try {
        in >> doc;
    } catch (...) {
        return false;
    }
    if (!doc.contains("messages") || !doc["messages"].is_array()) return false;
    json& msgs = doc["messages"];
    const std::size_t n = msgs.size();
    if (n <= keep_tail) return false;  // nothing to trim (caller deletes)
    json tail = json::array();
    for (std::size_t i = n - keep_tail; i < n; ++i) tail.push_back(msgs[i]);
    doc["messages"] = std::move(tail);
    in.close();
    return write_file(p.string(), doc.dump());
}
}  // namespace

std::uint64_t trim_to_cap(std::uint64_t cap_bytes, std::size_t keep_tail) {
    if (cap_bytes == 0) return 0;  // unlimited — never evict
    // The writer thread trims after its writes; Settings trims when the cap
    // changes. One at a time.
    static std::mutex trimMu;
    std::lock_guard<std::mutex> trimLock(trimMu);
    invalidate_content_index();  // the corpus may change under the search memo
    const std::string dir = cache_dir();
    if (dir.empty()) return 0;

    // Can we prove we are under cap without touching the disk? The estimate
    // over-counts (see note_cache_bytes_written), so "estimate <= cap" implies
    // "real <= cap" and a needed trim can never be skipped.
    {
        std::lock_guard<std::mutex> lk(g_size_mu);
        if (g_have_scan && g_since_force < kForceScanEvery &&
            g_scanned_total + g_written_since <= cap_bytes) {
            ++g_since_force;
            return 0;
        }
    }

    const std::uint64_t before = total_bytes();
    {
        std::lock_guard<std::mutex> lk(g_size_mu);
        g_scanned_total = before;
        g_written_since = 0;
        g_have_scan = true;
        g_since_force = 0;
    }
    if (before <= cap_bytes) return 0;  // already under cap

    std::uint64_t total = before;
    {
        std::vector<TxEntry> arts;
        for (fs::path& p : artifact_files(dir)) {
            TxEntry e;
            std::error_code sz;
            auto n = fs::file_size(p, sz);
            e.size = sz ? 0 : static_cast<std::uint64_t>(n);
            std::error_code mt;
            e.mtime = fs::last_write_time(p, mt);
            e.path = std::move(p);
            arts.push_back(std::move(e));
        }
        std::sort(arts.begin(), arts.end(),
                  [](const TxEntry& a, const TxEntry& b) { return a.mtime < b.mtime; });
        for (const auto& e : arts) {
            if (total <= cap_bytes) break;
            std::error_code rm;
            if (fs::remove(e.path, rm) && !rm)
                total = (total > e.size) ? (total - e.size) : 0;
        }
    }

    // Gather all transcript files (never sessions.json) with eviction metadata.
    std::error_code ec;
    std::vector<TxEntry> txs;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::string name = it->path().filename().string();
        if (name == "sessions.json") continue;      // spine — never evict
        if (!is_cache_file(name)) continue;          // only our tx_*.json
        TxEntry e;
        e.path = it->path();
        std::error_code sz;
        auto n = fs::file_size(it->path(), sz);
        e.size = sz ? 0 : static_cast<std::uint64_t>(n);
        std::error_code mt;
        e.mtime = fs::last_write_time(it->path(), mt);
        auto meta = peek_archived_and_count(it->path());
        e.archived = meta.first;
        e.msg_count = meta.second;
        txs.push_back(std::move(e));
    }

    // Eviction order: archived-first, then least-recently-opened (oldest mtime)
    // first within each group. That empties the threads least likely to be
    // reopened before touching anything the user is actively working in.
    std::sort(txs.begin(), txs.end(), [](const TxEntry& a, const TxEntry& b) {
        if (a.archived != b.archived) return a.archived;  // archived first
        return a.mtime < b.mtime;                          // oldest first
    });

    for (const auto& e : txs) {
        if (total <= cap_bytes) break;
        std::uint64_t reclaimed = 0;
        if (e.msg_count > keep_tail && trim_transcript_file(e.path, keep_tail)) {
            // Trimmed in place — recompute the shrunken file's size.
            std::error_code sz;
            auto after = fs::file_size(e.path, sz);
            const std::uint64_t newSize =
                sz ? 0 : static_cast<std::uint64_t>(after);
            reclaimed = (e.size > newSize) ? (e.size - newSize) : 0;
        } else {
            // At/under keep_tail messages (or trim failed): the whole file is
            // the eviction unit — remove it.
            std::error_code rm;
            if (fs::remove(e.path, rm) && !rm) reclaimed = e.size;
        }
        total = (total > reclaimed) ? (total - reclaimed) : 0;
    }

    const std::uint64_t after = total_bytes();
    {
        std::lock_guard<std::mutex> lk(g_size_mu);
        g_scanned_total = after;
        g_written_since = 0;
        g_have_scan = true;
        g_since_force = 0;
    }
    return (before > after) ? (before - after) : 0;
}

// ---- retention for downloaded artifacts and logs --------------------------
// The rules and the allow-list are explained in disk_cache.h. This half
// is only the scan, shared by the dry run and the real one so the two
// can't disagree about what an age means.
namespace {

std::mutex& retention_mutex() {
    static auto* mu = new std::mutex;
    return *mu;
}

// Where the helper logs live, and where the last-run record goes. The
// bundled helper and the launch scripts already write butterfly.log
// here (api/butterfly_client.cpp), so this is their directory, not a
// new one.
fs::path state_dir() {
    if (const char* p = std::getenv("HANABI_STATE_DIR"); p && *p) return p;
    if (const char* home = std::getenv("HOME"); home && *home)
        return fs::path(home) / ".local" / "state" /
               product_branding::kStorageName;
    return {};
}

// The optional bridge keeps its logs beside its configuration
// (scripts/run_muse.py), which is also where credentials live. That's
// exactly why the log scan names files instead of globbing: a wider
// pattern here would be a deletion rule over a config directory.
fs::path bridge_config_dir() {
    if (const char* p = std::getenv("HANABI_MUSE_CONFIG_DIR"); p && *p)
        return p;
    if (const char* home = std::getenv("HOME"); home && *home)
        return fs::path(home) / ".config" / product_branding::kStorageName;
    return {};
}

struct RetentionItem {
    fs::path path;
    std::uint64_t bytes = 0;
    bool log = false;
    bool current_log = false;  // cleared in place, never unlinked
    int days = 0;
};

// One lstat answers all three questions the scan asks, and lstat is the
// point: a symlink reads as a symlink here, where stat or
// is_regular_file would happily describe whatever it points at.
std::optional<struct stat> lstat_of(const fs::path& path) {
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) return std::nullopt;
    return st;
}

std::int64_t modified_at(const struct stat& st) {
#ifdef __APPLE__
    return static_cast<std::int64_t>(st.st_mtimespec.tv_sec);
#else
    return static_cast<std::int64_t>(st.st_mtim.tv_sec);
#endif
}

bool old_enough(const struct stat& st, int days, std::int64_t now) {
    if (days <= 0 || !S_ISREG(st.st_mode)) return false;
    return modified_at(st) <= now - static_cast<std::int64_t>(days) * 86400;
}

void collect_old_files(const fs::path& dir, int days, std::int64_t now,
                       bool log, std::vector<RetentionItem>& out) {
    // The directory itself may not be a link. An artifacts/ that points
    // at somebody's documents folder would otherwise turn an age rule
    // into a deletion rule over that folder.
    const auto dir_stat = lstat_of(dir);
    if (!dir_stat || !S_ISDIR(dir_stat->st_mode)) return;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        const auto st = lstat_of(it->path());
        if (!st || !old_enough(*st, days, now)) continue;
        out.push_back(RetentionItem{it->path(),
                                    static_cast<std::uint64_t>(st->st_size),
                                    log, false, days});
    }
}

// A backend namespace is the sixteen hex digits ns_token writes.
// Accepting any directory in the cache would also accept one a reader
// parked there, and the flat cache beside the namespaces is covered
// by name either way.
bool is_namespace_name(const std::string& name) {
    if (name.size() != 16) return false;
    for (const char c : name)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    return true;
}

std::vector<RetentionItem> scan_artifacts(int days, std::int64_t now) {
    std::vector<RetentionItem> out;
    if (days <= 0) return out;
    const fs::path base = flat_cache_base();
    if (base.empty()) return out;
    std::vector<fs::path> roots{base};
    std::error_code ec;
    for (fs::directory_iterator it(base, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (!is_namespace_name(it->path().filename().string())) continue;
        const auto st = lstat_of(it->path());
        if (st && S_ISDIR(st->st_mode)) roots.push_back(it->path());
    }
    for (const fs::path& root : roots) {
        collect_old_files(root / kArtifactDir, days, now, false, out);
        // People's photos are downloaded pictures with a day-long
        // freshness rule of their own, so an old one is fetched again
        // the next time that face is drawn.
        collect_old_files(root / "people", days, now, false, out);
    }
    return out;
}

// Exact names, plus a numbered rotation of one ("hanabi.log.1"). The
// app's own log joins the helper's here whether or not this build is
// the one that started writing it, because the file outlives builds.
bool log_name(const std::string& name, const char* const* known,
              std::size_t count, bool* current) {
    for (std::size_t i = 0; i < count; ++i) {
        const std::string base = known[i];
        if (name == base) {
            *current = true;
            return true;
        }
        if (name.size() > base.size() + 1 &&
            name.compare(0, base.size(), base) == 0 &&
            name[base.size()] == '.' &&
            name.find_first_not_of("0123456789", base.size() + 1) ==
                std::string::npos) {
            *current = false;
            return true;
        }
    }
    return false;
}

std::vector<RetentionItem> scan_logs(int days, std::int64_t now) {
    std::vector<RetentionItem> out;
    if (days <= 0) return out;
    static constexpr const char* kStateLogs[] = {"hanabi.log",
                                                 "butterfly.log"};
    static constexpr const char* kBridgeLogs[] = {
        "muse-chrome.log", "muse-bridge.log", "muse-gadget-bridge.log",
        "muse-widget-shapes.log"};
    const struct {
        fs::path dir;
        const char* const* names;
        std::size_t count;
    } places[] = {
        {state_dir(), kStateLogs, std::size(kStateLogs)},
        {bridge_config_dir(), kBridgeLogs, std::size(kBridgeLogs)},
    };
    for (const auto& place : places) {
        if (place.dir.empty()) continue;
        std::error_code ec;
        for (fs::directory_iterator it(place.dir, ec), end; !ec && it != end;
             it.increment(ec)) {
            bool current = false;
            if (!log_name(it->path().filename().string(), place.names,
                          place.count, &current))
                continue;
            const auto st = lstat_of(it->path());
            if (!st || !old_enough(*st, days, now)) continue;
            // An empty current log has nothing to reclaim, and counting
            // it would make every later run claim a file it didn't move.
            if (current && st->st_size == 0) continue;
            out.push_back(RetentionItem{it->path(),
                                        static_cast<std::uint64_t>(st->st_size),
                                        true, current, days});
        }
    }
    return out;
}

std::vector<RetentionItem> scan_retention(RetentionRules rules,
                                          std::int64_t now) {
    std::vector<RetentionItem> out = scan_artifacts(rules.artifact_days, now);
    std::vector<RetentionItem> logs = scan_logs(rules.log_days, now);
    out.insert(out.end(), std::make_move_iterator(logs.begin()),
               std::make_move_iterator(logs.end()));
    return out;
}

RetentionReport tally_of(const std::vector<RetentionItem>& items,
                         RetentionRules rules, std::int64_t now,
                         bool automatic) {
    RetentionReport report;
    report.ran_at = now;
    report.automatic = automatic;
    report.rules = rules;
    for (const RetentionItem& item : items) {
        RetentionTally& tally = item.log ? report.logs : report.artifacts;
        ++tally.files;
        tally.bytes += item.bytes;
    }
    return report;
}

fs::path retention_record() {
    const fs::path dir = state_dir();
    return dir.empty() ? fs::path{} : dir / "cleanup-report.json";
}

json tally_json(const RetentionTally& tally) {
    return {{"files", tally.files},
            {"bytes", tally.bytes},
            {"failed", tally.failed}};
}

void record_retention(const RetentionReport& report) {
    const fs::path path = retention_record();
    if (path.empty() || !ensure_dir(path.parent_path().string())) return;
    const json doc{{"version", 1},
                   {"ran_at", report.ran_at},
                   {"automatic", report.automatic},
                   {"artifact_days", report.rules.artifact_days},
                   {"log_days", report.rules.log_days},
                   {"artifacts", tally_json(report.artifacts)},
                   {"logs", tally_json(report.logs)}};
    // Counts and sizes only. A cleanup record naming the files it
    // removed would keep a list of what somebody downloaded in the
    // place they asked to have cleaned.
    write_file(path.string(), doc.dump());
}

}  // namespace

RetentionReport preview_retention(RetentionRules rules,
                                  std::int64_t now_seconds) {
    const std::int64_t now =
        now_seconds > 0 ? now_seconds
                        : static_cast<std::int64_t>(std::time(nullptr));
    std::lock_guard<std::mutex> lock(retention_mutex());
    return tally_of(scan_retention(rules, now), rules, now, false);
}

RetentionReport run_retention(RetentionRules rules, bool automatic,
                              std::int64_t now_seconds) {
    const std::int64_t now =
        now_seconds > 0 ? now_seconds
                        : static_cast<std::int64_t>(std::time(nullptr));
    std::lock_guard<std::mutex> lock(retention_mutex());
    RetentionReport report;
    report.ran_at = now;
    report.automatic = automatic;
    report.rules = rules;
    for (const RetentionItem& item : scan_retention(rules, now)) {
        RetentionTally& tally = item.log ? report.logs : report.artifacts;
        // Revalidated against the file that's there now, not the one
        // the scan saw. A download that landed again, a log a helper
        // just wrote to, or a path swapped for a link all stay, and
        // none of them counts as a failure.
        const auto st = lstat_of(item.path);
        if (!st || !old_enough(*st, item.days, now)) continue;
        const std::uint64_t bytes =
            static_cast<std::uint64_t>(st->st_size);
        bool removed = false;
        if (item.current_log) {
            if (bytes == 0) continue;
            const int fd = ::open(item.path.c_str(),
                                  O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
            if (fd >= 0) {
                struct stat opened {};
                removed = ::fstat(fd, &opened) == 0 &&
                          old_enough(opened, item.days, now) &&
                          ::ftruncate(fd, 0) == 0;
                ::close(fd);
            }
        } else {
            std::error_code ec;
            removed = fs::remove(item.path, ec) && !ec;
        }
        if (removed) {
            ++tally.files;
            tally.bytes += bytes;
        } else {
            ++tally.failed;
        }
    }
    if (report.artifacts.files > 0) {
        invalidate_cache_size_estimate();
        // Downloaded pictures are keyed by this epoch, so a picture
        // the cleanup took is fetched again instead of pointing at a
        // file that isn't there.
        g_epoch.fetch_add(1, std::memory_order_relaxed);
    }
    record_retention(report);
    return report;
}

std::optional<RetentionReport> last_retention_report() {
    const fs::path path = retention_record();
    if (path.empty()) return std::nullopt;
    std::ifstream in(path);
    if (!in) return std::nullopt;
    try {
        json doc;
        in >> doc;
        if (!doc.is_object() || doc.value("version", 0) != 1)
            return std::nullopt;
        RetentionReport report;
        report.ran_at = doc.value("ran_at", std::int64_t{0});
        if (report.ran_at <= 0) return std::nullopt;
        report.automatic = doc.value("automatic", false);
        report.rules.artifact_days = doc.value("artifact_days", 0);
        report.rules.log_days = doc.value("log_days", 0);
        const auto tally = [&doc](const char* key) {
            RetentionTally out;
            if (doc.contains(key) && doc[key].is_object()) {
                out.files = doc[key].value("files", std::size_t{0});
                out.bytes = doc[key].value("bytes", std::uint64_t{0});
                out.failed = doc[key].value("failed", std::size_t{0});
            }
            return out;
        };
        report.artifacts = tally("artifacts");
        report.logs = tally("logs");
        return report;
    } catch (...) {
        return std::nullopt;
    }
}

void run_retention_at_launch(RetentionRules rules) {
    if (rules.artifact_days <= 0 && rules.log_days <= 0) return;
    static std::atomic<bool> started{false};
    if (started.exchange(true)) return;
    // Detached, and nothing waits on it: a slow disk full of old
    // reports shouldn't hold the first window, and the record is where
    // the answer lands whenever it finishes.
    std::thread([rules] { run_retention(rules, true); }).detach();
}

}  // namespace api::disk_cache
