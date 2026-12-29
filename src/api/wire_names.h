#pragma once
// A deployment's own wire vocabulary, applied at every transport.
//
// Hanabi's code speaks the generic contract in docs/SERVER_API.md. A
// server that predates that contract may spell a GraphQL field, an enum,
// an input key or a journal field differently, and those spellings belong
// in the reader's private endpoint, not in this program. `wire_names`
// maps Hanabi's name to the server's; `wire_aliases` maps an extra server
// spelling back to Hanabi's for the way in only, because a server can
// carry two words for one state where the generic contract has one;
// `wire_prefixes` maps a Hanabi prefix to the server's for tokens and
// titles whose tail is data, like a machine-run name. `wire_queries`
// replaces a whole document when the shape differs, keyed by operation
// name. `wire_tokens` maps values only, for a word that is also a field
// name somewhere else -- a node class and a container field can't share
// one entry without one of them renaming the other. No map means the
// generic contract, byte for byte.
//
// The socket is not the only door. Frames also arrive over the events
// route, cards and preferences over the web companion, and a refusal's
// code rides an HTTP header, so the client applies this vocabulary at
// each of those boundaries rather than teaching parsers about it.
#include <map>
#include <string>
#include <utility>

#include "../../vendor/nlohmann/json.hpp"

namespace api::wire_names {

using json = nlohmann::json;
using Map = std::map<std::string, std::string>;

struct Vocabulary {
    Map names;     // Hanabi's name -> the server's (fields and values)
    Map aliases;   // an extra server spelling -> Hanabi's, inbound only
    Map prefixes;  // Hanabi's prefix -> the server's
    Map tokens;    // Hanabi's value -> the server's, never a field name
    [[nodiscard]] bool empty() const {
        return names.empty() && aliases.empty() && prefixes.empty() &&
               tokens.empty();
    }
};

inline bool word_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_';
}

inline std::string words(std::string text, const Map& names) {
    // Longest first isn't needed: whole-word matches can't overlap a longer
    // identifier, because the longer one's extra characters are word chars.
    for (const auto& [from, to] : names) {
        if (from.empty()) continue;
        std::string out;
        size_t i = 0;
        while (true) {
            const size_t p = text.find(from, i);
            if (p == std::string::npos) {
                out += text.substr(i);
                break;
            }
            const bool left = p == 0 || !word_char(text[p - 1]);
            const size_t e = p + from.size();
            const bool right = e == text.size() || !word_char(text[e]);
            out += text.substr(i, p - i);
            out += left && right ? to : from;
            i = e;
        }
        text = std::move(out);
    }
    return text;
}

inline Map reversed(const Map& names) {
    Map out;
    for (const auto& [a, b] : names)
        if (!b.empty()) out.emplace(b, a);
    return out;
}

// The inbound name map: the names reversed, plus the aliases. An alias
// never outranks a reversed name, so a spelling both maps claim keeps
// the round-tripping answer.
inline Map inbound_names(const Vocabulary& v) {
    Map out = reversed(v.names);
    for (const auto& [a, b] : v.aliases)
        if (!a.empty() && !b.empty()) out.emplace(a, b);
    return out;
}

// One token through a name map and then a prefix map. Exact first,
// because a whole token the endpoint named is a clearer instruction
// than a prefix it happens to share; among prefixes the longest wins.
inline std::string token(const std::string& s, const Map& names,
                         const Map& prefixes = {}) {
    if (const auto it = names.find(s); it != names.end()) return it->second;
    const std::pair<const std::string, std::string>* best = nullptr;
    for (const auto& p : prefixes)
        if (!p.first.empty() && s.rfind(p.first, 0) == 0 &&
            (best == nullptr || p.first.size() > best->first.size()))
            best = &p;
    return best != nullptr ? best->second + s.substr(best->first.size()) : s;
}

inline json translate(json in, const Map& names, const Map& prefixes,
                      const Map& tokens,
                      bool all_values, const std::string& parent = "") {
    if (names.empty() && prefixes.empty() && tokens.empty()) return in;
    if (in.is_object()) {
        json out = json::object();
        for (auto& [k, v] : in.items()) {
            const auto it = names.find(k);
            const std::string key = it == names.end() ? k : it->second;
            // The translated key names the field from here on. A token
            // under the server's spelling of a field is still that
            // field's token, and looking it up by the old key is how a
            // renamed field silently kept its renamed values.
            out[key] = translate(std::move(v), names, prefixes, tokens, all_values, key);
        }
        return out;
    }
    if (in.is_array()) {
        json out = json::array();
        for (auto& v : in)
            out.push_back(translate(std::move(v), names, prefixes, tokens, all_values, parent));
        return out;
    }
    if (in.is_string()) {
        const std::string s = in.get<std::string>();
        // Variables, previews and schemas travel as JSON in a string;
        // translate inside those, and only those. A message that happens
        // to start with a brace is somebody's words, not a document.
        static const char* json_keys[] = {"data", "variables", "params",
                                          "requested_schema"};
        bool nested_json = all_values;
        for (const auto k : json_keys) nested_json = nested_json || parent == k;
        if (nested_json && !s.empty() && (s.front() == '{' || s.front() == '[')) {
            json nested = json::parse(s, nullptr, false);
            if (!nested.is_discarded())
                return translate(std::move(nested), names, prefixes, tokens, all_values, parent).dump();
        }
        // Every field whose value is a word from a vocabulary rather than
        // prose: envelope and event types, an element's registry key
        // under both `t` and `element`, the queue's principal kind, a
        // container's namespace, origins, harnesses, models, node
        // classes, broker query ids, experiment slugs, and the state
        // words a transition carries. `title` rides along because a
        // placeholder and a machine-run name are vocabulary too; the
        // maps only claim exact tokens and stated prefixes, so an
        // ordinary title passes through untouched.
        static const char* token_keys[] = {
            "__typename", "access", "apply", "attention", "capabilities",
            "change_type", "cmd", "code", "control_modes", "declared",
            "defaultHarness", "defaultModel", "element", "frame", "from", "harness",
            "host_class", "id_type",
            "initial_modes", "key", "kind", "link_type", "may_add", "model",
            "model_key", "my_role", "namespace", "origin",
            "origin_application", "outcome", "placement", "queryId",
            "reason", "role", "sensitivity_mode", "slug", "space_type",
            "state", "surface", "t", "title", "to", "type", "usecase",
            "visibility"};
        bool is_token = all_values;
        for (const auto k : token_keys) is_token = is_token || parent == k;
        if (is_token) {
            // A value-only entry wins over a name, because it was stated
            // for exactly this field's kind of word.
            const std::string by_token = token(s, tokens);
            return by_token != s ? by_token : token(s, names, prefixes);
        }
    }
    return in;
}

inline json translate(json in, const Map& names, bool all_values,
                      const std::string& parent = "") {
    return translate(std::move(in), names, Map{}, Map{}, all_values, parent);
}

// By value on purpose. A catalog page is tens of thousands of JSON nodes,
// and a translator that copied every one beside the parsed page doubled
// the walk's peak for the sake of renaming a handful of keys. Callers
// that still need their document pay for that copy at the call, where it
// can be seen; the socket moves its frame in.
inline json inbound(json in, const Vocabulary& v) {
    return translate(std::move(in), inbound_names(v), reversed(v.prefixes),
                     reversed(v.tokens), false);
}
inline json outbound(json in, const Vocabulary& v) {
    return translate(std::move(in), v.names, v.prefixes, v.tokens, false);
}

// A whole JSON document in text, for the HTTP routes. Anything that
// isn't JSON -- a picture, a plain refusal -- comes back byte for byte.
inline std::string inbound_text(const std::string& text, const Vocabulary& v) {
    if (v.empty() || text.empty()) return text;
    json parsed = json::parse(text, nullptr, false);
    return parsed.is_discarded() ? text : inbound(std::move(parsed), v).dump();
}
inline std::string outbound_text(const std::string& text, const Vocabulary& v) {
    if (v.empty() || text.empty()) return text;
    json parsed = json::parse(text, nullptr, false);
    return parsed.is_discarded() ? text : outbound(std::move(parsed), v).dump();
}

// A refusal code out of an HTTP header, in Hanabi's spelling.
inline std::string inbound_code(const std::string& code, const Vocabulary& v) {
    return token(code, inbound_names(v));
}

inline std::string operation(const std::string& doc) {
    for (const char* kw : {"query ", "mutation "}) {
        size_t p = doc.find(kw);
        if (p != std::string::npos) {
            p += std::string(kw).size();
            size_t e = p;
            while (e < doc.size() && word_char(doc[e])) ++e;
            return doc.substr(p, e - p);
        }
    }
    return {};
}

inline std::string graphql_body(const std::string& body, const Vocabulary& v,
                                const Map& queries) {
    json root = json::parse(body, nullptr, false);
    if (!root.is_object() || !root.contains("query_text")) return body;
    const std::string doc = root["query_text"].get<std::string>();
    const auto q = queries.find(operation(doc));
    root["query_text"] = q != queries.end() ? q->second : words(doc, v.names);
    if (root.contains("variables") && root["variables"].is_string()) {
        json vars =
            json::parse(root["variables"].get<std::string>(), nullptr, false);
        if (!vars.is_discarded())
            root["variables"] = translate(std::move(vars), v.names, v.prefixes, v.tokens, true).dump();
    }
    return root.dump();
}
inline std::string graphql_body(const std::string& body, const Map& names,
                                const Map& queries) {
    return graphql_body(body, Vocabulary{names, {}, {}, {}}, queries);
}

}  // namespace api::wire_names
