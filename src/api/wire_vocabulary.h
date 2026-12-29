#pragma once

// The wire words this build has a name for, and one line when the server
// steps outside them.
//
// Naming a capability claims only that this build knows the token exists.
// Plenty of these are read by nobody, and an attach held while a draining
// owner hands a session back still times out exactly as before. What the
// list buys is the difference between growth somebody looked at and growth
// nobody was watching: without it, a token the server started advertising
// last Tuesday looks exactly like one that has always been there.
//
// The list is the server's capability constants as the reference's
// generated contract carried them on 2026-12-19, in the same refresh as
// tests/fixtures/journal/session_event_types.txt. This repo cannot
// regenerate from the server crate, so the pair rots together and wants
// re-reading on a cadence rather than trusting. automatic_model_routing_v1
// arrived after that contract and showed up as drift on a live connect the
// same day, which is the mechanism working as intended.
//
// Drift never changes what the client does. It reports each distinct value
// once per process, because an unknown tag in a long backfill is hundreds of
// frames and one fact. The same bounded record feeds Debug: a stderr line
// nobody launched from a terminal to see isn't diagnostics, and a payload
// would be too much to keep for a panel people screenshot. Axis, sanitized
// word and a count are the whole record.

#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"

namespace api::wire {

inline const std::unordered_set<std::string>& known_capabilities() {
    static const std::unordered_set<std::string> known = {
    "app_notes_v1", "archive_v1", "automatic_model_routing_v1", "attach_open_v1", "attach_pending_v1",
    "auth_remediation_report_v1", "channel_replies_binding_state_v1",
    "channel_replies_bound_v1", "channel_replies_reply_target_v1", "channel_replies_v1",
    "client_context_v1", "control_mode_switch_v1", "corr_v1", "cos_record_v1",
    "create_app_notes_v1", "create_input_metadata_v1", "create_node_provision_exact_v1",
    "create_node_v1", "create_v2", "delete_v1", "edit_queued_apply_v1",
    "element_questions_typed_v1", "element_questions_v1", "elements_v1", "exec_v1",
    "extend_elicitation_v1", "fast_command_v1", "fleet_filter_v1", "fleet_roots_v1",
    "fork_any_point_v1", "fork_v2", "fork_with_prompt_compact_v1",
    "fork_with_prompt_input_v1", "fork_with_prompt_v1", "freeze_v1", "halt_v1",
    "harness_config_describe_v1", "harness_config_v1", "incognito_create_v1",
    "ingress_commands_v1", "input_attachments_v1", "input_idempotency", "input_uploads_v1",
    "internet_level_switch_v1", "internet_level_switch_v2", "internet_level_switch_v3",
    "keyed_interrupt_echo_v1", "latency_v1", "mcp_effective_v1", "memory_change_notes_v1",
    "model_failover_v1", "mux_v1", "node_service_authorization_v1", "notify_v1",
    "page_data_v1", "page_floor_v1", "panel_action_v1", "personal_memory_access_v1",
    "queue_item_ops_v1", "recap_v1", "refile_v1", "register_artifact_v1",
    "registration_remediation_v1", "rename_author_v1", "rename_v1", "report_status_v1",
    "retry_element_share_v1", "rewind_v1", "session_typing_v1", "set_confinement_v1",
    "signals_watch_options_v1", "skills_v1", "startup_folder_v1", "tasks_v1", "tuning_v1",
    "url_session_context_v2", "user_harness_config_v1", "view_board_v1", "voice_turn_v1",
    };
    return known;
}

struct Drift {
    std::string axis;
    std::string value;
    std::uint64_t count = 0;
};

// Distinct words kept. A server one release ahead sends a handful; a hostile
// or broken one shouldn't be able to grow this record without bound by
// inventing a fresh tag per frame. Overflow is counted, not hidden.
inline constexpr std::size_t kDriftWordsKept = 64;

namespace detail {
struct DriftRecord {
    std::mutex mu;
    std::vector<Drift> entries;  // first-seen order, which is reading order
    std::uint64_t words_not_kept = 0;
};
inline DriftRecord& drift_record() {
    static DriftRecord record;
    return record;
}
}  // namespace detail

// One line per distinct value, per process. The value is bounded and stripped
// of anything that is not printable, since it came off the wire and a log
// line is not a place for a server to put control characters. Every sighting
// still counts, so Debug can tell one stray frame from a fleet that changed.
inline bool note_drift(const char* axis, const std::string& raw) {
    std::string value;
    for (unsigned char c : raw) {
        if (value.size() >= 80) break;
        value.push_back(c > 0x20 && c < 0x7f ? static_cast<char>(c) : '?');
    }
    if (value.empty()) value = "(empty)";
    {
        auto& record = detail::drift_record();
        std::lock_guard<std::mutex> lk(record.mu);
        for (Drift& entry : record.entries)
            if (entry.axis == axis && entry.value == value) {
                ++entry.count;
                return false;
            }
        if (record.entries.size() >= kDriftWordsKept) {
            ++record.words_not_kept;
            return false;
        }
        record.entries.push_back({axis, value, 1});
    }
    std::fprintf(stderr, "[wire] drift axis=%s value=%s\n", axis, value.c_str());
    return true;
}

inline std::vector<Drift> drift_entries() {
    auto& record = detail::drift_record();
    std::lock_guard<std::mutex> lk(record.mu);
    return record.entries;
}
inline std::uint64_t drift_words_not_kept() {
    auto& record = detail::drift_record();
    std::lock_guard<std::mutex> lk(record.mu);
    return record.words_not_kept;
}
inline void reset_drift_for_test() {
    auto& record = detail::drift_record();
    std::lock_guard<std::mutex> lk(record.mu);
    record.entries.clear();
    record.words_not_kept = 0;
}

// What the client did about a word on this axis, in the reader's words.
// Diagnostics that only name the word leave the important question open:
// whether anything on screen is wrong because of it.
inline const char* drift_consequence(const std::string& axis) {
    if (axis == "capability") return "not offered; this build doesn't send it";
    if (axis == "event_type" || axis == "undecided_event")
        return "shown as an unknown row, payload kept off screen";
    if (axis == "thread_state" || axis == "resolved_status" ||
        axis == "attention_state")
        return "left unknown rather than guessed";
    if (axis == "tool_outcome") return "settled, but not called a failure";
    if (axis == "queued_apply") return "kept on the queue; editing it isn't offered";
    if (axis == "plan_status" || axis == "goal_phase")
        return "left unknown in the plan";
    if (axis == "notice_kind") return "message shown as a generic notice";
    if (axis == "access") return "treated as unstated; the server still enforces writes";
    if (axis == "run_outcome") return "shown in the server's own word";
    if (axis == "block_kind") return "increment not folded into the reply";
    return "ignored";
}
inline std::string drift_axis_label(const std::string& axis) {
    if (axis == "queued_apply") return "queued boundary";
    if (axis == "undecided_event") return "event";
    if (axis == "resolved_status") return "thread status";
    std::string out = axis;
    for (char& c : out)
        if (c == '_') c = ' ';
    return out;
}

// What one hello advertised. `advertised` separates an empty list from no
// list at all: the first is the server answering, the second is a shape this
// build does not know, and the verbs below do not all read those the same way.
struct Capabilities {
    bool advertised = false;
    std::unordered_set<std::string> tokens;

    [[nodiscard]] bool has(const std::string& token) const {
        return tokens.count(token) != 0;
    }
    // For a verb an older server refuses loudly. A list that exists and omits
    // the token is evidence; no list is not, so it does not block.
    [[nodiscard]] bool permits(const std::string& token) const {
        return !advertised || has(token);
    }
};

inline Capabilities capabilities_from(const nlohmann::json& hello) {
    Capabilities out;
    if (!hello.is_object() || !hello.contains("capabilities") ||
        !hello.at("capabilities").is_array())
        return out;
    out.advertised = true;
    for (const auto& value : hello.at("capabilities"))
        if (value.is_string()) out.tokens.insert(value.get<std::string>());
    for (const std::string& token : out.tokens)
        if (known_capabilities().count(token) == 0) note_drift("capability", token);
    return out;
}

inline void note_connection_capabilities(const std::vector<std::string>& tokens) {
    for (const std::string& token : tokens)
        if (known_capabilities().count(token) == 0) note_drift("capability", token);
}

}  // namespace api::wire
