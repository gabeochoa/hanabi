#pragma once

// The notice kinds the server can put on a `notice` event, and how each
// reads in a transcript.
//
// A notice used to be one shape for every kind: the word "notice" in the
// alarm colour, then the message. That is the shape the reference had before
// it ruled on kinds, and it makes opposite news read the same -- a model
// declining to continue and a session quietly saying where its skills come
// from both wore red. The table below is the one place a wire kind becomes
// a title and a loudness, mirroring the reference's ruling for each kind.
//
// Tolerance is the other half. The parser keeps the wire word verbatim in
// the row's subtitle, and a word this build predates folds to Unknown here:
// it draws as the generic platform notice, one row, never a dropped frame.
// A future kind is therefore cheap until somebody rules on it, and ruling
// on it is adding a row to this table.
//
// The six kinds the reference added most recently (2026-11-16) are
// conversation_lost, ancestor_halted, mcp_roster_updated, memory_not_loaded,
// settings_switch and plugin_hook; delivery_failures_parked and
// directory_context_unavailable followed, and the reference itself draws
// those two as the generic platform notice, which is what they say here.

#include <string>
#include <string_view>

namespace api::notice_kinds {

enum class Kind {
    Refusal,
    ModelRetry,
    SkillDigestMismatch,
    SkillLoadFailed,
    NoReply,
    ApprovalTimeoutsParked,
    MediaWithheld,
    Components,
    BudgetBreached,
    ConversationLost,
    AncestorHalted,
    McpRosterUpdated,
    MemoryNotLoaded,
    SettingsSwitch,
    PluginHook,
    DeliveryFailuresParked,
    DirectoryContextUnavailable,
    Unknown,
};

// How loudly a notice reads. Alert is the alarm colour, Attention is the
// highlight ink, Informational is the faint ink: an observation with no
// action owed must not shout.
enum class Severity { Alert, Attention, Informational };

inline Kind from_wire(std::string_view wire) {
    if (wire == "refusal") return Kind::Refusal;
    if (wire == "model_retry") return Kind::ModelRetry;
    if (wire == "skill_digest_mismatch") return Kind::SkillDigestMismatch;
    if (wire == "skill_load_failed") return Kind::SkillLoadFailed;
    if (wire == "no_reply") return Kind::NoReply;
    if (wire == "approval_timeouts_parked") return Kind::ApprovalTimeoutsParked;
    if (wire == "media_withheld") return Kind::MediaWithheld;
    if (wire == "components") return Kind::Components;
    if (wire == "budget_breached") return Kind::BudgetBreached;
    if (wire == "conversation_lost") return Kind::ConversationLost;
    if (wire == "ancestor_halted") return Kind::AncestorHalted;
    if (wire == "mcp_roster_updated") return Kind::McpRosterUpdated;
    if (wire == "memory_not_loaded") return Kind::MemoryNotLoaded;
    if (wire == "settings_switch") return Kind::SettingsSwitch;
    if (wire == "plugin_hook") return Kind::PluginHook;
    if (wire == "delivery_failures_parked") return Kind::DeliveryFailuresParked;
    if (wire == "directory_context_unavailable") return Kind::DirectoryContextUnavailable;
    return Kind::Unknown;
}

inline std::string_view wire_name(Kind kind) {
    switch (kind) {
        case Kind::Refusal: return "refusal";
        case Kind::ModelRetry: return "model_retry";
        case Kind::SkillDigestMismatch: return "skill_digest_mismatch";
        case Kind::SkillLoadFailed: return "skill_load_failed";
        case Kind::NoReply: return "no_reply";
        case Kind::ApprovalTimeoutsParked: return "approval_timeouts_parked";
        case Kind::MediaWithheld: return "media_withheld";
        case Kind::Components: return "components";
        case Kind::BudgetBreached: return "budget_breached";
        case Kind::ConversationLost: return "conversation_lost";
        case Kind::AncestorHalted: return "ancestor_halted";
        case Kind::McpRosterUpdated: return "mcp_roster_updated";
        case Kind::MemoryNotLoaded: return "memory_not_loaded";
        case Kind::SettingsSwitch: return "settings_switch";
        case Kind::PluginHook: return "plugin_hook";
        case Kind::DeliveryFailuresParked: return "delivery_failures_parked";
        case Kind::DirectoryContextUnavailable: return "directory_context_unavailable";
        case Kind::Unknown: break;
    }
    return "";
}

inline bool is_known(std::string_view wire) {
    return from_wire(wire) != Kind::Unknown;
}

// The row's heading, written out rather than derived from the wire word:
// "model_retry" with its underscore swapped reads as a field name, and
// "Retrying" is what actually happened.
inline const char* title(Kind kind) {
    switch (kind) {
        case Kind::Refusal: return "Refused";
        case Kind::ModelRetry: return "Retrying";
        case Kind::SkillDigestMismatch: return "Skill changed on disk";
        case Kind::SkillLoadFailed: return "Skill could not load";
        case Kind::NoReply: return "No reply";
        case Kind::ApprovalTimeoutsParked: return "Parked after approval timeouts";
        case Kind::MediaWithheld: return "Older media withheld";
        case Kind::Components: return "Plugins not all loaded";
        case Kind::BudgetBreached: return "Budget reached";
        case Kind::ConversationLost: return "Conversation lost";
        case Kind::AncestorHalted: return "Ancestor halted";
        case Kind::McpRosterUpdated: return "Tool roster updated";
        case Kind::MemoryNotLoaded: return "Memory not loaded";
        case Kind::SettingsSwitch: return "Skills from settings";
        case Kind::PluginHook: return "Plugin hook";
        case Kind::DeliveryFailuresParked:
        case Kind::DirectoryContextUnavailable:
        case Kind::Unknown: return "Platform notice";
    }
    return "Platform notice";
}

inline Severity severity(Kind kind) {
    switch (kind) {
        case Kind::Refusal: return Severity::Alert;
        case Kind::ApprovalTimeoutsParked: return Severity::Alert;
        case Kind::BudgetBreached: return Severity::Alert;
        case Kind::McpRosterUpdated: return Severity::Informational;
        case Kind::SettingsSwitch: return Severity::Informational;
        case Kind::ModelRetry:
        case Kind::SkillDigestMismatch:
        case Kind::SkillLoadFailed:
        case Kind::NoReply:
        case Kind::MediaWithheld:
        case Kind::Components:
        case Kind::ConversationLost:
        case Kind::AncestorHalted:
        case Kind::MemoryNotLoaded:
        case Kind::PluginHook:
        case Kind::DeliveryFailuresParked:
        case Kind::DirectoryContextUnavailable:
        case Kind::Unknown: return Severity::Attention;
    }
    return Severity::Attention;
}

// Whether a notice with this kind carries a heading of its own. The two
// generic kinds and anything unrecognised do not: the reference draws them
// as the plain platform notice, and inventing a heading from the wire word
// would put a field name in front of the reader.
inline bool has_own_title(Kind kind) {
    return kind != Kind::Unknown && kind != Kind::DeliveryFailuresParked &&
           kind != Kind::DirectoryContextUnavailable;
}

// The one line a notice row shows: its heading, then the server's message.
// The new kinds carry no separate detail line in the reference -- the
// message is the whole notice -- so nothing is read from an info bag here.
// An unrecognised kind keeps the old shape exactly: the message, or the
// wire word when there is no message, so a kind this build predates still
// reads instead of vanishing.
inline std::string display_line(std::string_view wire, const std::string& message) {
    const Kind kind = from_wire(wire);
    if (!has_own_title(kind)) {
        if (!message.empty()) return message;
        return wire.empty() ? std::string(title(kind)) : std::string(wire);
    }
    const std::string heading(title(kind));
    if (message.empty() || message == heading) return heading;
    return heading + " \xe2\x80\x94 " + message;
}

// The folded line: the first non-blank line, at most 120 characters.
// Characters, not bytes -- a notice in another script shouldn't fold at
// forty letters because each one took three bytes to say.
inline std::string one_line(std::string_view text) {
    std::string_view line;
    std::size_t at = 0;
    while (at <= text.size()) {
        const std::size_t nl = text.find('\n', at);
        std::string_view candidate =
            text.substr(at, nl == std::string_view::npos ? text.size() - at : nl - at);
        while (!candidate.empty() && (candidate.front() == ' ' || candidate.front() == '\t' ||
                                      candidate.front() == '\r'))
            candidate.remove_prefix(1);
        while (!candidate.empty() && (candidate.back() == ' ' || candidate.back() == '\t' ||
                                      candidate.back() == '\r'))
            candidate.remove_suffix(1);
        if (!candidate.empty()) { line = candidate; break; }
        if (nl == std::string_view::npos) break;
        at = nl + 1;
    }
    std::size_t chars = 0, cut = line.size();
    for (std::size_t i = 0; i < line.size(); ++i) {
        if ((static_cast<unsigned char>(line[i]) & 0xc0u) == 0x80u) continue;
        if (++chars == 121) { cut = i; break; }
    }
    if (chars <= 120) return std::string(line);
    // 119 characters and the ellipsis make the 120.
    chars = 0;
    for (std::size_t i = 0; i < cut; ++i) {
        if ((static_cast<unsigned char>(line[i]) & 0xc0u) == 0x80u) continue;
        if (++chars == 120) { cut = i; break; }
    }
    return std::string(line.substr(0, cut)) + "\xe2\x80\xa6";
}

// Whether the row earns its chevron. A notice the reader can already
// read whole -- one line, inside the room the row has without the
// control, and nothing behind it -- doesn't need a disclosure pushing
// its words right. Anything the folded line cut, a second line, extra
// detail, or a line wider than the row keeps the chevron, because then
// it's the only way to the rest.
inline bool needs_disclosure(std::string_view text, std::string_view info,
                             float line_w, float room) {
    const auto trimmed = [](std::string_view v) {
        while (!v.empty() && (v.front() == ' ' || v.front() == '\t' ||
                              v.front() == '\r' || v.front() == '\n'))
            v.remove_prefix(1);
        while (!v.empty() && (v.back() == ' ' || v.back() == '\t' ||
                              v.back() == '\r' || v.back() == '\n'))
            v.remove_suffix(1);
        return v;
    };
    if (!trimmed(info).empty()) return true;
    if (one_line(text) != trimmed(text)) return true;
    return line_w > room;
}

}  // namespace api::notice_kinds
