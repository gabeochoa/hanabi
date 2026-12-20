#pragma once

// A wake row that names its source.
//
// A delivery used to fold behind a head naming only its kind, so a timer, a
// landed diff and a child settling all read as platform weather. The join
// is the work: the delivery carries the subscription it fired, the
// subscription carries what was asked for, and a child row elsewhere in
// the page carries the title. This header turns whatever of that the wire
// actually gave us into one line and a tooltip, and invents nothing when
// a field isn't there.

#include <cstdint>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace api::wake {

using nlohmann::json;

struct Detail {
    std::string label;
    std::string tooltip;
    bool subagent = false;
};

namespace detail {

inline std::string str(const json& j, const char* key) {
    if (!j.is_object() || !j.contains(key)) return "";
    const json& v = j.at(key);
    if (v.is_string()) return v.get<std::string>();
    if (v.is_number_integer()) return std::to_string(v.get<std::int64_t>());
    return "";
}

inline const json& obj(const json& j, const char* key) {
    static const json kEmpty = json::object();
    if (!j.is_object() || !j.contains(key) || !j.at(key).is_object())
        return kEmpty;
    return j.at(key);
}

inline std::string first(const json& a, const json& b, const char* key) {
    const std::string x = str(a, key);
    return x.empty() ? str(b, key) : x;
}

inline std::string in_quotes(std::string_view s, std::size_t cap = 48) {
    if (s.size() <= cap) return "\"" + std::string(s) + "\"";
    std::size_t cut = cap;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xc0u) == 0x80u)
        --cut;
    return "\"" + std::string(s.substr(0, cut)) + "\xe2\x80\xa6\"";
}

inline void add(std::string& out, std::string_view name, std::string_view value) {
    if (value.empty()) return;
    if (!out.empty()) out += "\n";
    out += name;
    out += ": ";
    out += value;
}

}  // namespace detail

inline Detail from_delivery(const json& event, const json& subscription,
                            std::string_view child_title = {}) {
    using namespace detail;
    const json& key = obj(event, "key");
    const json& spec = obj(subscription, "spec");
    std::string kind = first(key, subscription, "kind");
    if (kind.empty()) kind = str(spec, "kind");
    const std::string sub = str(event, "subscription");
    const std::string body = str(event, "body");
    Detail out;

    if (kind == "child" || kind == "subagent" || kind == "sub_agent") {
        out.subagent = true;
        const std::string child = first(key, event, "child");
        const std::string name = !child_title.empty()
                                     ? std::string(child_title)
                                     : (!str(key, "title").empty() ? str(key, "title") : child);
        std::string outcome = first(key, event, "outcome");
        if (outcome.empty()) {
            if (body.find("failed") != std::string::npos) outcome = "failed";
            else if (body.find("completed") != std::string::npos) outcome = "completed";
            else if (body.find("stopped") != std::string::npos) outcome = "stopped";
        }
        out.label = "sub-agent";
        if (!name.empty()) out.label += " '" + name + "'";
        out.label += " finished";
        if (!outcome.empty()) out.label += " (" + outcome + ")";
    } else if (kind == "timer" || kind == "schedule" || kind == "scheduled") {
        const std::string instruction =
            !first(subscription, spec, "instruction").empty()
                ? first(subscription, spec, "instruction")
                : first(subscription, spec, "prompt");
        if ((key.is_object() && key.contains("resume") &&
             ((key.at("resume").is_boolean() && key.at("resume").get<bool>()) ||
              str(key, "resume") == "true")) ||
            kind == "scheduled" ||
            body.find("scheduled resume") != std::string::npos)
            out.label = "Delivered \xe2\x80\x94 scheduled resume";
        else {
            out.label = "timer";
            if (!sub.empty()) out.label += " sub-" + sub;
            if (!instruction.empty()) out.label += ": " + in_quotes(instruction);
        }
    } else if (kind == "event") {
        out.label = "event";
        if (!sub.empty()) out.label += " sub-" + sub;
        const std::string source = first(key, spec, "source");
        const std::string type = !first(key, spec, "event_type").empty()
                                     ? first(key, spec, "event_type")
                                     : first(key, spec, "type");
        const std::string entity = first(key, spec, "entity");
        std::string what;
        for (const std::string& part : {source, type, entity}) {
            if (part.empty()) continue;
            if (!what.empty()) what += " ";
            what += part;
        }
        if (!what.empty()) out.label += ": " + what;
    } else if (kind == "peer" || kind == "message" || kind == "session") {
        const std::string name = !first(key, event, "title").empty()
                                     ? first(key, event, "title")
                                     : first(key, event, "session");
        out.label = "message";
        if (!name.empty()) out.label += " from '" + name + "'";
    } else if (kind == "goal_drive" || kind == "goal") {
        out.label = "goal driver";
    } else if (kind == "hook") {
        out.label = "hook output";
        if (!sub.empty()) out.label += " sub-" + sub;
    } else {
        out.label = kind.empty() ? "subscription" : kind;
        if (!sub.empty()) out.label += " sub-" + sub;
    }

    add(out.tooltip, "subscription", sub.empty() ? "" : "sub-" + sub);
    add(out.tooltip, "kind", kind);
    add(out.tooltip, "session", first(key, event, "session"));
    add(out.tooltip, "child", first(key, event, "child"));
    add(out.tooltip, "outcome", first(key, event, "outcome"));
    add(out.tooltip, "source", first(key, spec, "source"));
    add(out.tooltip, "event", first(key, spec, "event_type"));
    add(out.tooltip, "entity", first(key, spec, "entity"));
    add(out.tooltip, "actor", first(key, event, "actor"));
    add(out.tooltip, "instruction", first(subscription, spec, "instruction"));
    if (!spec.empty()) add(out.tooltip, "spec", spec.dump());
    add(out.tooltip, "hook", first(event, subscription, "hook_outcome"));
    return out;
}

}  // namespace api::wake
