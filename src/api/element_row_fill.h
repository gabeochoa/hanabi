#pragma once

// A Query's rows, and a template filled from one of them.
//
// The broker answers with whatever the declared query returns; `each` names
// the list inside it (or the one object a chart reads whole), `key` names a
// row, `patch` overlays rows the agent already knows about, and the template
// repeats once per row with `{row.path}` and `bind` filled in. A row that
// arrives degraded stays readable -- missing fields read as empty, never as
// a placeholder a person has to decode. Pure.

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "element_broker.h"

namespace api::elements::rows {

// One dotted path into a value: names, and numbers for array places. `$` is
// the value itself.
inline const Json* at_path(const Json& v, std::string_view path) {
    if (path.empty() || path == "$") return &v;
    const Json* at = &v;
    while (!path.empty()) {
        const std::size_t dot = path.find('.');
        const std::string_view step = path.substr(0, dot);
        path = dot == std::string_view::npos ? "" : path.substr(dot + 1);
        if (at->is_object() && at->contains(std::string(step))) {
            at = &at->at(std::string(step));
        } else if (at->is_array() && step == "length") {
            static thread_local Json length;
            length = at->size();
            at = &length;
        } else if (at->is_array() && !step.empty() &&
                   step.find_first_not_of("0123456789") ==
                       std::string_view::npos) {
            const std::size_t i =
                static_cast<std::size_t>(std::stoul(std::string(step)));
            if (i >= at->size()) return nullptr;
            at = &(*at)[i];
        } else {
            return nullptr;
        }
    }
    return at;
}

inline std::string key_of(const Json& row, const std::string& key) {
    const Json* v = at_path(row, key);
    return v ? string_of(*v) : std::string();
}

// The rows a Query lists, capped, with its patch laid over them by key. A
// patch for a row the answer does not hold changes nothing: the answer is
// the reader's data, and the patch only annotates it.
inline std::vector<Json> rows_of(const Json& result, const Node& query) {
    const std::string each = prop_string(query, "each");
    const std::string key = prop_string(query, "key");
    const int limit =
        prop_int(query, "limit", 1, broker::kMaxRows, broker::kMaxRows);
    std::vector<Json> out;
    const Json* target = at_path(result, each);
    if (target == nullptr) return out;
    if (target->is_array()) {
        for (const Json& row : *target) {
            if (static_cast<int>(out.size()) >= limit) break;
            out.push_back(row.is_object() ? row : Json{{"value", row}});
        }
    } else if (target->is_object()) {
        out.push_back(*target);
    }
    const Json& patch = prop(query, "patch");
    if (patch.is_array() && !key.empty())
        for (Json& row : out)
            for (const Json& over : patch)
                if (over.is_object() && key_of(over, key) == key_of(row, key) &&
                    !key_of(row, key).empty())
                    for (const auto& [name, value] : over.items())
                        row[name] = value;
    return out;
}

namespace detail {
inline std::string words_of(const Json& v) {
    if (v.is_null()) return {};
    if (v.is_array()) {
        std::string out;
        for (const Json& item : v) {
            const std::string w = words_of(item);
            if (w.empty()) continue;
            if (!out.empty()) out += ' ';
            out += w;
        }
        return out;
    }
    if (v.is_object()) return {};
    return string_of(v);
}

// `{row.path}` and `{row.path|fallback}` in one string. A string that is
// exactly one placeholder without a fallback keeps the value's own type, so
// a Progress value or a chart's rows arrive as data rather than as words.
inline Json fill_string(const std::string& text, const Json& row) {
    if (text.find("{row") == std::string::npos) return text;
    std::string out;
    std::size_t at = 0;
    int filled = 0;
    const Json* only = nullptr;
    bool only_fallback = false;
    while (at < text.size()) {
        const std::size_t open = text.find("{row", at);
        if (open == std::string::npos) break;
        const std::size_t close = text.find('}', open);
        if (close == std::string::npos) break;
        const std::string inside =
            text.substr(open + 1, close - open - 1);  // row.path|fb
        if (inside != "row" && inside.rfind("row.", 0) != 0 &&
            inside.rfind("row|", 0) != 0) {
            out += text.substr(at, close + 1 - at);
            at = close + 1;
            continue;
        }
        const std::size_t bar = inside.find('|');
        const std::string path = inside.substr(0, bar);
        const std::string fallback =
            bar == std::string::npos ? "" : inside.substr(bar + 1);
        const Json* v = path == "row"
                            ? &row
                            : at_path(row, std::string_view(path).substr(4));
        out += text.substr(at, open - at);
        const std::string words = v ? words_of(*v) : "";
        out += words.empty() ? fallback : words;
        ++filled;
        only = v;
        only_fallback = bar != std::string::npos;
        at = close + 1;
    }
    out += text.substr(at);
    if (filled == 1 && !only_fallback && only != nullptr &&
        !only->is_string() && text.front() == '{' && text.back() == '}' &&
        text.find('}') == text.size() - 1)
        return *only;
    return out;
}

inline Json fill_value(const Json& v, const Json& row) {
    if (v.is_string()) return fill_string(v.get<std::string>(), row);
    if (v.is_array()) {
        Json out = Json::array();
        for (const Json& item : v) out.push_back(fill_value(item, row));
        return out;
    }
    if (v.is_object()) {
        Json out = Json::object();
        for (const auto& [name, value] : v.items())
            out[name] = fill_value(value, row);
        return out;
    }
    return v;
}
}  // namespace detail

// One template node filled from one row: props at any depth, the words
// between its tags, its own text, and `bind` resolved to the value it names.
// A nested Query keeps its own template -- its rows are its own.
inline Node fill_node(Node n, const Json& row) {
    // A Node copy shares its children, so filling in place would let the
    // first row overwrite the template every later row reads.
    if (n.layout) n.layout = std::make_shared<Node>(*n.layout);
    for (auto& child : n.children)
        if (child.node) child.node = std::make_shared<Node>(*child.node);
    const Json bind = prop(n, "bind");
    n.props = detail::fill_value(n.props, row);
    if (n.props.is_object()) n.props.erase("bind");
    if (bind.is_object())
        for (const auto& [name, path] : bind.items()) {
            if (!path.is_string()) continue;
            const std::string p = path.get<std::string>();
            const Json* v = nullptr;
            if (p == "row")
                v = &row;
            else if (p.rfind("row.", 0) == 0)
                v = at_path(row, std::string_view(p).substr(4));
            if (v != nullptr && !v->is_null())
                n.props[name] = *v;
            else
                n.props.erase(name);
        }
    if (n.own) {
        const Json filled = detail::fill_string(*n.own, row);
        n.own = filled.is_string() ? filled.get<std::string>()
                                   : detail::words_of(filled);
    }
    if (n.layout) *n.layout = fill_node(*n.layout, row);
    for (auto& child : n.children) {
        if (child.is_text) {
            const Json filled = detail::fill_string(child.text, row);
            child.text = filled.is_string() ? filled.get<std::string>()
                                            : detail::words_of(filled);
        } else if (child.node && n.type != "std/Query") {
            *child.node = fill_node(*child.node, row);
        }
    }
    return n;
}

}  // namespace api::elements::rows
