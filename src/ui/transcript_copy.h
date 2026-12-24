#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../api/ask_history.h"
#include "../api/create_title.h"
#include "../api/element_rows.h"
#include "../api/types.h"

namespace hanabi::transcript_copy {

inline std::string clipboard_text(std::string_view content) {
    while (!content.empty() && (content.back() == '\n' || content.back() == '\r'))
        content.remove_suffix(1);
    return std::string(content);
}

inline bool is_worth_showing(std::string_view content) {
    return !clipboard_text(content).empty();
}

inline bool is_turn_start(const api::Message& m) {
    return m.role == api::Role::User && m.kind == api::EventKind::Text;
}

inline bool offers_copy_message(const api::Message& m) {
    if (m.kind == api::EventKind::Element) return is_worth_showing(m.text);
    if (m.role == api::Role::Tool || m.role == api::Role::System) return false;
    switch (m.kind) {
        case api::EventKind::Text:
        case api::EventKind::Delivery: return is_worth_showing(m.text);
        default: return false;
    }
}

inline int index_of(const std::vector<api::Message>& messages, std::string_view id) {
    if (id.empty()) return -1;
    for (std::size_t i = 0; i < messages.size(); ++i)
        if (messages[i].id == id) return static_cast<int>(i);
    return -1;
}

struct TurnSpan {
    int first = -1;
    int last = -1;
    bool empty() const { return first < 0; }
};
inline int turn_start_index(const std::vector<api::Message>& messages, int at) {
    if (at < 0 || at >= static_cast<int>(messages.size())) return -1;
    int start = at;
    while (start > 0 && !is_turn_start(messages[static_cast<std::size_t>(start)])) --start;
    return start;
}
inline std::string_view turn_key_at(const std::vector<api::Message>& messages, int at) {
    const int start = turn_start_index(messages, at);
    if (start < 0) return {};
    return messages[static_cast<std::size_t>(start)].id;
}
inline TurnSpan turn_around(const std::vector<api::Message>& messages, std::string_view id) {
    const int at = index_of(messages, id);
    if (at < 0) return {};
    const int start = turn_start_index(messages, at);
    int end = at;
    while (end + 1 < static_cast<int>(messages.size()) &&
           !is_turn_start(messages[static_cast<std::size_t>(end + 1)]))
        ++end;
    return {start, end};
}

inline std::string lowercased(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

inline bool is_thinking_text(const api::Message& m) {
    return m.role == api::Role::Assistant && m.subtitle == "thinking";
}

inline std::string tool_line(const api::Message& m) {
    std::string line = "tool: " + (m.subtitle.empty() ? std::string("unknown") : m.subtitle);
    if (!m.tool_node.empty()) line += " on " + m.tool_node;
    if (!m.tool_status.empty()) line += " \xe2\x80\x94 " + m.tool_status;
    return line;
}

inline std::string body_of(const api::Message& m) {
    std::string out;
    if (m.role == api::Role::Tool) {
        out = "*" + tool_line(m) + "*\n\n";
    } else {
        switch (m.kind) {
            case api::EventKind::Thinking: return "";
            case api::EventKind::Compaction: out = "*(context compacted)*\n\n"; break;
            // The reference's rule and forked-from line, without the part
            // after "from" this repo can't prove: the ledger elides it and
            // the wire contract documents no payload, so no source title or
            // id reaches the clipboard.
            case api::EventKind::ForkBoundary:
                out = "---\n\n*(forked from another conversation)*\n\n";
                break;
            case api::EventKind::RunOutcome: break;
            case api::EventKind::Artifact:
                out = "*(artifact: " + m.subtitle +
                      (m.text.empty() ? std::string() : " \xe2\x80\x94 " + m.text) +
                      ")*\n\n";
                break;
            case api::EventKind::Skill:
                out = "*(skill: " + (m.text.empty() ? m.subtitle : m.text) + ")*\n\n";
                break;
            case api::EventKind::Node:
            case api::EventKind::Status:
            case api::EventKind::Plan:
            case api::EventKind::Goal:
            case api::EventKind::SubAgent: out = "*(" + lowercased(m.text) + ")*\n\n"; break;
            case api::EventKind::Notice: out = "> **notice** \xe2\x80\x94 " + m.text + "\n\n"; break;
            case api::EventKind::Unsupported:
                out = "> **" + (m.subtitle.empty() ? std::string("unknown event") : m.subtitle) +
                      "** \xe2\x80\x94 " + m.text + "\n\n";
                break;
            case api::EventKind::Delivery:
                out = "### **Delivered**" + (m.subtitle.empty() ? "" : " (" + m.subtitle + ")") +
                      "\n\n" + m.text + "\n\n";
                break;
            case api::EventKind::Element: out = api::elements::export_block(m); break;
            case api::EventKind::Ask: {
                out = "### **The agent asks**\n\n";
                if (!m.text.empty()) out += m.text + "\n\n";
                out += "*(" + api::ask_history::head(m.ask()) + ")*\n\n";
                if (const std::string detail = api::ask_history::detail(m.ask());
                    !detail.empty())
                    out += detail + "\n\n";
                break;
            }
            case api::EventKind::ToolCall: out = "*" + tool_line(m) + "*\n\n"; break;
            case api::EventKind::Text:
            default:
                if (m.role == api::Role::User) {
                    out = "### **You**\n\n" + m.text + "\n\n";
                } else if (m.role == api::Role::System) {
                    out = "*(" + lowercased(m.text) + ")*\n\n";
                } else if (is_thinking_text(m)) {
                    return "";
                } else {
                    out = "### **Assistant**\n\n" + m.text + "\n\n";
                }
                break;
        }
    }
    for (const api::Attachment& a : m.attachments) {
        const std::string_view name = !a.name.empty() ? a.name : a.path;
        if (!name.empty()) out += "*(attachment: " + std::string(name) + ")*\n\n";
    }
    if (!m.run_outcome.empty())
        out += "---\n\n*(turn " + m.run_outcome +
               (m.run_note.empty() ? std::string() : " \xc2\xb7 " + m.run_note) + ")*\n\n";
    return out;
}

inline std::string render_turn(const std::vector<api::Message>& messages, TurnSpan span) {
    std::string out;
    if (span.empty()) return out;
    for (int i = span.first; i <= span.last; ++i) out += body_of(messages[static_cast<std::size_t>(i)]);
    while (out.size() >= 2 && out.compare(out.size() - 2, 2, "\n\n") == 0) out.pop_back();
    return out;
}

inline std::string copy_message_payload(const std::vector<api::Message>& messages,
                                        std::string_view id) {
    const int at = index_of(messages, id);
    if (at < 0) return {};
    const api::Message& m = messages[static_cast<std::size_t>(at)];
    if (!offers_copy_message(m)) return {};
    return clipboard_text(m.text);
}
inline std::string copy_turn_payload(const std::vector<api::Message>& messages,
                                     std::string_view id) {
    return render_turn(messages, turn_around(messages, id));
}

// A title the catalog resolved is already the reference's ladder -- human,
// stored, subject, headline (api::create_title::named_title) -- except for
// the two words that mean it found nothing. Export wants eight characters
// of the id there, not "(untitled)", and a name a person typed wins even
// when it's exactly the create placeholder.
inline std::string_view usable_export_title(std::string_view t, bool human = false) {
    while (!t.empty() && (t.front() == ' ' || t.front() == '\t' || t.front() == '\n' || t.front() == '\r')) t.remove_prefix(1);
    while (!t.empty() && (t.back() == ' ' || t.back() == '\t' || t.back() == '\n' || t.back() == '\r')) t.remove_suffix(1);
    if (t.empty()) return {};
    if (!human && (t == api::create_title::kCreatePlaceholder || t == "New task" ||
                   t == "(untitled)"))
        return {};
    return t;
}
inline std::string export_title(std::string_view catalogTitle, std::string_view openTitle,
                                std::string_view id, bool catalogHuman = false,
                                bool openHuman = false) {
    if (const auto t = usable_export_title(catalogTitle, catalogHuman); !t.empty())
        return std::string(t);
    if (const auto t = usable_export_title(openTitle, openHuman); !t.empty())
        return std::string(t);
    return std::string(id.substr(0, 8));
}
inline std::string export_title(const api::SessionSummary* catalog,
                                const api::SessionSummary* open, std::string_view id) {
    return export_title(catalog ? catalog->title : std::string_view{},
                        open ? open->title : std::string_view{}, id,
                        catalog != nullptr && catalog->title_is_human,
                        open != nullptr && open->title_is_human);
}

inline std::string render_transcript(const std::vector<api::Message>& messages,
                                     std::string_view title) {
    std::string out = "# ";
    out += title;
    out += "\n\n";
    for (const api::Message& m : messages) out += body_of(m);
    return out;
}

inline std::optional<std::string> export_clipboard_payload(const api::Session* attached,
                                                           const api::SessionSummary* catalog,
                                                           std::string_view id) {
    if (attached == nullptr || attached->summary.id != id) return std::nullopt;
    return render_transcript(attached->messages,
                             export_title(catalog, &attached->summary, id));
}

}
