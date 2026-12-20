#pragma once

// The annotated element tree the server journals with every card, kept whole.
//
// Hanabi used to flatten a card to a string at parse time and throw the tree
// away, so nothing nested could draw, link, tick, or answer the agent. This
// file is the tree itself: each node carries its registry key, its own
// instance id when the agent named it, its validated props, its children
// (text or nodes), and the annotations the server wrote at emit -- its own
// text, its filled layout, whether it is a control, whether that layout
// leaves out an action, and, on a button row inside a layout, the host event
// each button sends. The ladder (element_ladder.h) plans from this; the
// renderer draws the plan. Pure: JSON in, structs out, so the unit tests pin
// it without a window.
//
// Decoding never fails a whole card for one bad part. A child that is not a
// node and not text stays in the tree marked unreadable, a tree past the
// byte cap is left off the row entirely (the projection still draws), and
// depth and node counts are bounded the way the reference bounds them.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"

namespace api::elements {

using Json = nlohmann::json;

inline constexpr std::size_t kTreeMaxBytes = 1024 * 1024;
inline constexpr int kTreeMaxDepth = 24;
inline constexpr std::size_t kTreeMaxNodes = 4000;
inline constexpr std::size_t kOwnTextMaxBytes = 16 * 1024;

// Cut `s` to at most `cap` bytes without splitting a UTF-8 sequence. An
// oversized projection or own text truncates rather than dropping the card:
// half a card reads better than an unsupported-event line.
inline std::string truncate_utf8(std::string s, std::size_t cap) {
    if (s.size() <= cap) return s;
    std::size_t n = cap;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    s.resize(n);
    return s;
}

// ---- the one numeric clamp -------------------------------------------------
//
// Every numeric prop reads through here. The wire is agent output, so 1e19,
// a float where a whole number belongs, a numeric string a Query row filled,
// and plain junk all arrive sooner or later; each lands on a sane value
// inside the caller's range instead of trapping or wrapping.

inline std::optional<double> finite_number(const Json& v) {
    if (v.is_number()) {
        const double d = v.get<double>();
        if (std::isfinite(d)) return d;
        return std::nullopt;
    }
    if (v.is_string()) {
        const std::string& s = v.get_ref<const std::string&>();
        if (s.empty() || s.size() > 64) return std::nullopt;
        char* end = nullptr;
        const double d = std::strtod(s.c_str(), &end);
        if (end == s.c_str() + s.size() && std::isfinite(d)) return d;
    }
    return std::nullopt;
}

inline long long clamp_int(const Json& v, long long lo, long long hi,
                           long long fallback) {
    const auto d = finite_number(v);
    if (!d) return std::clamp(fallback, lo, hi);
    if (*d <= static_cast<double>(lo)) return lo;
    if (*d >= static_cast<double>(hi)) return hi;
    return static_cast<long long>(std::trunc(*d));
}

inline double clamp_double(const Json& v, double lo, double hi,
                           double fallback) {
    const auto d = finite_number(v);
    if (!d) return std::clamp(fallback, lo, hi);
    return std::clamp(*d, lo, hi);
}

// ---- the tree ---------------------------------------------------------------

struct ButtonEvent {
    std::string instance;  // the host node the tap answers
    std::string event;
    Json payload = Json::object();
    bool operator==(const ButtonEvent&) const = default;
};

struct Node {
    std::string type;             // `t`: the resolved registry key
    std::string instance;         // `i`: the node's own id, when named
    Json props = Json::object();  // `p`
    struct Child {
        bool is_text = false;
        bool unreadable = false;
        std::string text;
        std::shared_ptr<Node> node;
    };
    std::vector<Child> children;     // `c`
    std::optional<std::string> own;  // `o`: the server's own text for this node
    std::shared_ptr<Node>
        layout;                   // `l`: the filled stand-in, when there is one
    bool control = false;         // `a`: the node can send an event
    bool layout_partial = false;  // `lp`: the layout leaves out an action
    // `b`: on a button row inside a layout, the event each button sends,
    // keyed by the button's id.
    std::vector<std::pair<std::string, ButtonEvent>> button_events;

    [[nodiscard]] const ButtonEvent* button_event(const std::string& id) const {
        for (const auto& [key, event] : button_events)
            if (key == id) return &event;
        return nullptr;
    }
};

namespace tree_detail {
struct Budget {
    std::size_t nodes = 0;
};
inline std::optional<Node> decode_node(const Json& v, int depth,
                                       Budget& budget);
inline std::optional<Node> decode_node(const Json& v, int depth,
                                       Budget& budget) {
    if (!v.is_object() || depth > kTreeMaxDepth ||
        budget.nodes >= kTreeMaxNodes)
        return std::nullopt;
    if (!v.contains("t") || !v.at("t").is_string()) return std::nullopt;
    Node n;
    n.type = v.at("t").get<std::string>();
    if (n.type.empty() || n.type.size() > 128) return std::nullopt;
    ++budget.nodes;
    if (v.contains("i") && v.at("i").is_string())
        n.instance = v.at("i").get<std::string>();
    if (v.contains("p") && v.at("p").is_object()) n.props = v.at("p");
    if (v.contains("o") && v.at("o").is_string())
        n.own = truncate_utf8(v.at("o").get<std::string>(), kOwnTextMaxBytes);
    n.control =
        v.contains("a") && v.at("a").is_boolean() && v.at("a").get<bool>();
    n.layout_partial =
        v.contains("lp") && v.at("lp").is_boolean() && v.at("lp").get<bool>();
    if (v.contains("b") && v.at("b").is_object()) {
        for (const auto& [id, raw] : v.at("b").items()) {
            if (!raw.is_object()) continue;
            ButtonEvent e;
            if (raw.contains("i") && raw.at("i").is_string())
                e.instance = raw.at("i").get<std::string>();
            if (raw.contains("e") && raw.at("e").is_string())
                e.event = raw.at("e").get<std::string>();
            if (raw.contains("p") && raw.at("p").is_object())
                e.payload = raw.at("p");
            if (!e.instance.empty() && !e.event.empty())
                n.button_events.emplace_back(id, std::move(e));
        }
    }
    if (v.contains("c") && v.at("c").is_array()) {
        for (const Json& raw : v.at("c")) {
            Node::Child child;
            if (raw.is_string()) {
                child.is_text = true;
                child.text = raw.get<std::string>();
            } else if (auto node = decode_node(raw, depth + 1, budget)) {
                child.node = std::make_shared<Node>(std::move(*node));
            } else {
                // One bad child never sinks the card: it stays, marked, and
                // the ladder counts it as fallen text rather than guessing.
                child.unreadable = true;
            }
            n.children.push_back(std::move(child));
        }
    }
    if (v.contains("l"))
        if (auto layout = decode_node(v.at("l"), depth + 1, budget))
            n.layout = std::make_shared<Node>(std::move(*layout));
    return n;
}
}  // namespace tree_detail

inline std::optional<Node> node_from_json(const Json& v) {
    tree_detail::Budget budget;
    return tree_detail::decode_node(v, 0, budget);
}

// The tree a stored JSON string carries. A string past the cap, one that
// does not parse, or a root that is not a node reads as no tree; the caller
// keeps the projection.
inline std::optional<Node> tree_from_string(std::string_view text) {
    if (text.empty() || text.size() > kTreeMaxBytes) return std::nullopt;
    const Json v = Json::parse(text.begin(), text.end(), nullptr, false);
    if (v.is_discarded()) return std::nullopt;
    return node_from_json(v);
}

// The bytes to store for a wire tree, or "" when there is no usable tree or
// it runs past the cap. The root must decode as a node, so the old
// `{"kind":"table"}` shapes in fixtures never masquerade as annotated trees.
inline std::string tree_bytes(const Json& v) {
    if (!v.is_object()) return {};
    if (!node_from_json(v)) return {};
    std::string bytes = v.dump();
    if (bytes.size() > kTreeMaxBytes) return {};
    return bytes;
}

// Whether any node carries an annotation. A card journaled before
// annotations (or while the switch was off) has none, and it keeps the
// reading Hanabi always gave it rather than a half-planned ladder.
inline bool annotated(const Node& n) {
    if (n.own || n.layout || n.control || n.layout_partial ||
        !n.button_events.empty())
        return true;
    for (const auto& child : n.children)
        if (child.node && annotated(*child.node)) return true;
    return false;
}

inline std::uint64_t tree_hash(std::string_view bytes) {
    std::uint64_t h = 1469598103934665603ull;
    for (const char c : bytes) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ull;
    }
    return h;
}

// ---- reading props ----------------------------------------------------------

inline const Json& prop(const Node& n, const char* key) {
    static const Json kNull;
    if (n.props.is_object() && n.props.contains(key)) return n.props.at(key);
    return kNull;
}
inline const Json& field(const Json& v, const char* key) {
    static const Json kNull;
    if (v.is_object() && v.contains(key)) return v.at(key);
    return kNull;
}
inline std::string string_of(const Json& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    if (v.is_number_unsigned())
        return std::to_string(v.get<unsigned long long>());
    if (v.is_number_float() && std::isfinite(v.get<double>())) return v.dump();
    return {};
}
inline std::string prop_string(const Node& n, const char* key) {
    const Json& v = prop(n, key);
    return v.is_string() ? v.get<std::string>() : std::string();
}
inline std::string field_string(const Json& v, const char* key) {
    const Json& f = field(v, key);
    return f.is_string() ? f.get<std::string>() : std::string();
}
inline bool prop_bool(const Node& n, const char* key, bool fallback = false) {
    const Json& v = prop(n, key);
    return v.is_boolean() ? v.get<bool>() : fallback;
}
inline bool field_bool(const Json& v, const char* key, bool fallback = false) {
    const Json& f = field(v, key);
    return f.is_boolean() ? f.get<bool>() : fallback;
}
inline int prop_int(const Node& n, const char* key, int lo, int hi,
                    int fallback) {
    return static_cast<int>(clamp_int(prop(n, key), lo, hi, fallback));
}

// The words between a node's tags. String children join as written; element
// children contribute nothing here, because a text kind's words are its text.
inline std::string text_children(const Node& n) {
    std::string out;
    for (const auto& child : n.children)
        if (child.is_text) out += child.text;
    return out;
}

// The filter words a node carries for an enclosing Tabs or Toggle: a string
// of space- or comma-separated words, or an array of them.
inline std::vector<std::string> tags_of(const Node& n) {
    std::vector<std::string> out;
    const Json& tag = prop(n, "tag");
    const auto add = [&out](std::string s) {
        if (!s.empty() && std::find(out.begin(), out.end(), s) == out.end())
            out.push_back(std::move(s));
    };
    if (tag.is_string()) {
        std::string cur;
        for (const char c : tag.get_ref<const std::string&>()) {
            if (c == ' ' || c == ',' || c == '\t' || c == '\n') {
                add(cur);
                cur.clear();
            } else {
                cur += c;
            }
        }
        add(cur);
    } else if (tag.is_array()) {
        for (const Json& v : tag)
            if (v.is_string()) add(v.get<std::string>());
    }
    return out;
}

inline bool has_tag(const Node& n, const std::string& word) {
    const auto tags = tags_of(n);
    return std::find(tags.begin(), tags.end(), word) != tags.end();
}

// One link rule everywhere a card links: an https address, a path on the web
// app, or a `?dock=` address on the session's own page. The tree is agent
// output, so `javascript:`, `data:`, plain http, a protocol-relative host
// and a backslash spelling of one all stay unpressable.
inline bool href_ok(std::string_view href) {
    if (href.empty() || href.size() > 4096) return false;
    for (const char c : href)
        if (c == ' ' || c == '\\' || static_cast<unsigned char>(c) < 0x20)
            return false;
    if (href.rfind("https://", 0) == 0) {
        const std::string_view rest = href.substr(8);
        return !rest.empty() && rest.front() != '/' && rest.front() != '.';
    }
    if (href.rfind("?dock=", 0) == 0) {
        const std::string_view rest = href.substr(6);
        return !rest.empty() &&
               rest.find_first_of("#&") == std::string_view::npos;
    }
    return href.front() == '/' && (href.size() == 1 || href[1] != '/');
}

// A card's link as an address a browser can open, given the web app's origin
// and the session's own page. "" when the link is not one this client opens.
inline std::string resolve_href(std::string_view href, std::string_view origin,
                                std::string_view session_page) {
    if (!href_ok(href)) return {};
    if (href.rfind("https://", 0) == 0) return std::string(href);
    if (href.rfind("?dock=", 0) == 0)
        return session_page.empty()
                   ? std::string()
                   : std::string(session_page) + std::string(href);
    return origin.empty() ? std::string()
                          : std::string(origin) + std::string(href);
}

}  // namespace api::elements
