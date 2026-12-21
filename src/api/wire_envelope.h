#pragma once

// One server envelope off the chat socket, and the two messages that are
// about the connection rather than about a command.
//
// The socket speaks `{"sub":N,"msg":{...}}`: sub 0 is the control channel
// and sub 1 is the one session subscription a connection may hold. Most
// messages go straight to whoever is waiting, but two never should:
//
//   * `connection_hello` (sub 0) answers the dial's `corr=1` ask. It
//     carries the capability tokens that ride no attach reply, so the queue
//     records it and moves on rather than handing a turn reader a frame
//     that is not part of the turn.
//   * `detached` (sub 1) is how a multiplexed session ends. The unmarked
//     dialect closed the socket; this one keeps it open and says so, and a
//     reader that waits for a close nobody sends burns its whole reply
//     timeout. This connection carries exactly one session, so its end is
//     the connection's end. Three reasons used to arrive as a coded error
//     first, and they keep that shape here, so a moved session or a revoked
//     reader still reads as the refusal it is rather than as weather.
//
// Pure: JSON in, a verdict out. The queue owns the waiting.

#include <cstdint>
#include <string>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"

namespace api::wire_envelope {

using json = nlohmann::json;

inline constexpr int64_t kControlSub = 0;
inline constexpr int64_t kSessionSub = 1;

enum class Kind {
    Message,           // hand the msg to whoever is waiting
    ConnectionHello,   // recorded, never delivered
    Detached,          // the session ended; the connection ends with it
    Dropped,           // not an envelope this client can read
};

struct Envelope {
    Kind kind = Kind::Dropped;
    json msg;                    // Message, and Detached when it carries a coded error
    std::string closed_reason;   // Detached: why, in the close's own words
    std::vector<std::string> capabilities;  // ConnectionHello
    std::string app_id_state;               // ConnectionHello: what the dial carried
};

inline std::string string_at(const json& j, const char* key) {
    if (!j.is_object() || !j.contains(key) || !j.at(key).is_string()) return {};
    return j.at(key).get<std::string>();
}

// The coded error a detach reason stands in for, when the unmarked dialect
// sent one. Every other reason -- requested, overflow, trimmed, one this
// build has not heard of -- was a bare close and stays one.
inline json detached_coded_error(const std::string& reason) {
    if (reason == "host_draining")
        return json{{"type", "error"},
                    {"message", "host draining for a restart; reconnect to re-route"},
                    {"code", "host_draining"}};
    if (reason == "fenced")
        return json{{"type", "error"},
                    {"message", "session taken over by another host; reconnect to re-route"},
                    {"code", "session_moved"}};
    if (reason == "access_revoked")
        return json{{"type", "error"},
                    {"message", "session access was revoked"},
                    {"required", "read"},
                    {"actual", "none"},
                    {"reason", "insufficient_access"},
                    {"code", "access_revoked"}};
    return json();
}

inline Envelope read_root(const json& root) {
    if (root.is_discarded() || !root.is_object() || !root.contains("msg") ||
        !root.at("msg").is_object())
        return {};
    // A missing sub reads as the control channel, which is what this client
    // assumed before it looked at all; a sub that is present and not a whole
    // number is not an envelope, because guessing at it could put a control
    // message on the session's lane or the other way round.
    int64_t sub = kControlSub;
    if (root.contains("sub")) {
        if (!root.at("sub").is_number_integer()) return {};
        sub = root.at("sub").get<int64_t>();
        if (sub < 0) return {};
    }
    Envelope out;
    out.msg = root.at("msg");
    const std::string type = string_at(out.msg, "type");
    if (type == "connection_hello" && sub == kControlSub) {
        out.kind = Kind::ConnectionHello;
        if (out.msg.contains("capabilities") && out.msg.at("capabilities").is_array())
            for (const json& c : out.msg.at("capabilities"))
                if (c.is_string()) out.capabilities.push_back(c.get<std::string>());
        out.app_id_state = string_at(out.msg, "app_id_state");
        out.msg = json();
        return out;
    }
    if (type == "detached") {
        // Only the session subscription can detach. The same word on the
        // control channel is not this connection's session ending, and
        // taking it as one would end a healthy command.
        if (sub != kSessionSub) return {};
        const std::string reason = string_at(out.msg, "reason");
        out.kind = Kind::Detached;
        out.closed_reason = "detached: " + (reason.empty() ? "unknown" : reason);
        out.msg = detached_coded_error(reason);
        return out;
    }
    out.kind = Kind::Message;
    return out;
}

inline Envelope read(const std::string& text) {
    return read_root(json::parse(text, nullptr, false));
}

// The server uses one refusal for an absent, unregistered and
// unallowlisted app id, and its sentence says the call "has none" in all
// three cases. The connection hello already told us whether the dial
// carried a well-formed id, so use that fact rather than sending the
// reader hunting for an export that was there all along.
inline json explain_error(json msg, const std::string& app_id_state) {
    if (string_at(msg, "type") != "error" ||
        string_at(msg, "code") != "app_id_not_allowed")
        return msg;
    const bool sent = app_id_state == "present" ||
                      app_id_state == "registered" ||
                      app_id_state == "unregistered" ||
                      app_id_state == "unverified";
    msg["message"] =
        sent ? "this backend does not accept Hanabi's app id for its "
               "internal socket (app_id_not_allowed). The server "
               "saw the id on the dial, so its registration or allowlist "
               "is the blocker, not your sign-in or a missing export"
             : "this backend does not accept this call to its internal "
               "socket (app_id_not_allowed). No well-formed app id "
               "reached it on the dial, or the deployment did not say";
    return msg;
}

}  // namespace api::wire_envelope
