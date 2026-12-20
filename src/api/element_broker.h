#pragma once

// Live data through the broker: the request a Query or a meta card makes, and
// the answer it may keep.
//
// `POST /api/elements/query` runs one declared query as the person reading,
// under the same access rules everywhere. An agent's own GraphQL or data
// definition runs only in the owner's live session; every other reader gets
// declared queries only, and the renderer asks for nothing it may not run.
// Answers hold for the declared ttl, failures never hold, and a transient
// answer earns two retries where a timeout earns one. Pure, clock as an
// argument; the transport is the client's web call, which already carries
// the cookie and the CSRF header this route wants.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "element_tree.h"

namespace api::elements::broker {

inline constexpr const char* kRoute = "/api/elements/query";
inline constexpr std::size_t kMaxAnswerBytes = 256 * 1024;
inline constexpr int kMaxRows = 200;

struct Request {
    std::string query_id;
    Json args = Json::object();
    std::int64_t ttl_ms = 30000;
    bool agent_written = false;
    [[nodiscard]] std::string key() const {
        return query_id + "\n" + args.dump();
    }
    [[nodiscard]] std::string body() const {
        return Json{{"queryId", query_id}, {"args", args}}.dump();
    }
};

struct Source {
    std::optional<Request> request;
    std::string reason;  // why there is no request, in the web's words
};

// What a std/Query reads: exactly one of graphql, data or declared.
inline Source query_source(const Node& n) {
    const bool graphql = prop(n, "graphql").is_string();
    const bool data = prop(n, "data").is_object();
    const bool declared = prop(n, "declared").is_string();
    if (graphql + data + declared > 1)
        return {{}, "Query takes only one of graphql=, data= or declared=."};
    if (data) return {Request{"std.data", prop(n, "data"), 30000, true}, ""};
    if (graphql) {
        Json args{{"document", prop_string(n, "graphql")}};
        if (prop(n, "vars").is_object()) args["variables"] = prop(n, "vars");
        return {Request{"std.graphql", args, 30000, true}, ""};
    }
    if (declared) {
        Json args =
            prop(n, "args").is_object() ? prop(n, "args") : Json::object();
        return {Request{prop_string(n, "declared"), args, 30000, false}, ""};
    }
    return {{},
            "Query needs graphql=\"\xe2\x80\xa6\", data={\xe2\x80\xa6} or "
            "declared=\"\xe2\x80\xa6\"."};
}

// The digits of an artifact reference, whether the agent wrote the id or its
// viewer address.
inline std::string artifact_id_of(std::string_view ref) {
    const bool url = ref.find("/a/") != std::string_view::npos;
    if (url) ref = ref.substr(ref.find("/a/") + 3);
    std::string digits;
    for (const char c : ref) {
        if (c < '0' || c > '9') break;
        digits += c;
    }
    return url || digits.size() == ref.size() ? digits : std::string();
}

// A meta card's declared query, with the ttl that query declares.
inline std::optional<Request> meta_request(const Node& n) {
    if (!prop_bool(n, "live", true)) return std::nullopt;
    const auto by_id = [&n](const char* id,
                            std::int64_t ttl) -> std::optional<Request> {
        const std::string value = prop_string(n, "id");
        if (value.empty()) return std::nullopt;
        return Request{id, Json{{"id", value}}, ttl, false};
    };
    if (n.type == "meta/Diff") return by_id("meta.diff", 30000);
    if (n.type == "meta/Task") return by_id("meta.task", 30000);
    if (n.type == "meta/Session") return by_id("meta.session", 10000);
    if (n.type == "meta/Person") {
        const std::string unix = prop_string(n, "unixname");
        if (unix.empty()) return std::nullopt;
        return Request{"meta.person", Json{{"unixname", unix}}, 300000, false};
    }
    if (n.type == "meta/Artifact") {
        const std::string id = artifact_id_of(prop_string(n, "id"));
        if (id.empty()) return std::nullopt;
        return Request{"meta.artifact", Json{{"id", id}}, 60000, false};
    }
    return std::nullopt;
}

struct Answer {
    bool ok = false;
    Json result;
    std::string error;
    bool transient = false;  // worth the 400ms and 1.2s retries
    bool timeout = false;    // worth one 1.2s retry
};

inline Answer parse_answer(int status, const std::string& body) {
    Answer out;
    if (body.size() > kMaxAnswerBytes) {
        out.error = "the answer was too large for a card";
        return out;
    }
    const Json v = Json::parse(body, nullptr, false);
    if (status == 200 && v.is_object() && v.contains("result")) {
        out.ok = true;
        out.result = v.at("result");
        return out;
    }
    out.error = v.is_object() ? field_string(v, "error") : std::string();
    if (out.error.empty())
        out.error = status == 0
                        ? "the broker was unreachable"
                        : "the broker answered " + std::to_string(status);
    out.timeout = status == 504;
    out.transient =
        status == 0 || status == 502 || status == 503 || status >= 500;
    if (out.timeout) out.transient = false;
    return out;
}

// When the next retry should run, or nothing when the answer is final.
// `attempt` counts the tries already made.
inline std::optional<std::int64_t> retry_delay_ms(const Answer& a,
                                                  int attempt) {
    if (a.ok) return std::nullopt;
    if (a.timeout)
        return attempt < 2 ? std::optional<std::int64_t>(1200) : std::nullopt;
    if (a.transient) {
        if (attempt == 1) return 400;
        if (attempt == 2) return 1200;
    }
    return std::nullopt;
}

// Held answers, by request. A redrawn piece shows its held rows on the first
// frame; a failure holds nothing, so the next draw may ask again.
class Cache {
   public:
    [[nodiscard]] std::optional<Json> held(const Request& r,
                                           std::int64_t now_ms) const {
        const auto it = by_key_.find(r.key());
        if (it == by_key_.end() || now_ms - it->second.at_ms >= r.ttl_ms)
            return std::nullopt;
        return it->second.result;
    }
    // The last good answer whatever its age: a failed refresh keeps the rows.
    [[nodiscard]] std::optional<Json> last_good(const Request& r) const {
        const auto it = by_key_.find(r.key());
        return it == by_key_.end() ? std::nullopt
                                   : std::optional<Json>(it->second.result);
    }
    void hold(const Request& r, const Answer& a, std::int64_t now_ms) {
        if (!a.ok) return;
        if (by_key_.size() >= 256) by_key_.erase(by_key_.begin());
        by_key_[r.key()] = Held{a.result, now_ms};
    }

   private:
    struct Held {
        Json result;
        std::int64_t at_ms = 0;
    };
    std::map<std::string, Held> by_key_;
};

}  // namespace api::elements::broker
