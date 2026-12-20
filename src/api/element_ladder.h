#pragma once

// The card ladder: every piece of an annotated tree, planned on its own.
//
// For each node the plan asks three questions in order. Can Hanabi draw this
// kind natively, props and all? Else, did the server fill a layout for it --
// a stand-in made of core pieces, which takes the same steps node by node?
// Else the piece shows its own text, and its children still climb: a card
// Hanabi has never heard of keeps the table and the buttons inside it. Any
// piece that fell ends the card with exactly one door to the web, worded for
// whether a fallen piece was asking the reader for something.
//
// This alone turns unknown collections from a projection into their layout,
// which is most of what agents emit. The claims below are Hanabi's own row:
// a kind is claimed only where the renderer actually draws it, and the
// except paths name the props it does not draw yet, in the shared grammar
// (`fields[].showWhen`, `series[].axis`, null never matching). Where Hanabi
// draws more than the reference claims -- a chart's rows and encoding, a
// table's row buttons, a Query's data block -- the row says so, and the door
// appears only when something truly fell.

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "element_tree.h"

namespace api::elements {

enum class Rung { Native, Layout, Text };

struct Capabilities {
    bool broker = false;  // live parts can run their query as the reader
    bool agent_queries =
        false;  // the owner's live session may run agent GraphQL
    bool operator==(const Capabilities&) const = default;
};

// The kinds the renderer draws itself. Everything else takes its layout or
// its text, honestly, until a lane draws it -- a claim the renderer cannot
// honour would swallow a layout the server already filled.
inline bool claims_native(std::string_view type) {
    static constexpr const char* kNative[] = {
        "meta/Artifact", "meta/Diff",         "meta/Person",  "meta/Session",
        "meta/Task",     "std/Actions",       "std/Ask",      "std/AvatarGroup",
        "std/Badge",     "std/Breadcrumbs",   "std/Callout",  "std/Card",
        "std/Chart",     "std/ClickableCard", "std/Code",     "std/Collapsible",
        "std/Confirm",   "std/Diff",          "std/Divider",  "std/EmptyState",
        "std/Facts",     "std/Grid",          "std/Heading",  "std/Icon",
        "std/ItemList",  "std/Kbd",           "std/KeyValue", "std/Link",
        "std/List",      "std/Markdown",      "std/Person",   "std/Progress",
        "std/Query",     "std/Quote",         "std/Section",  "std/Select",
        "std/Skeleton",  "std/Sources",       "std/Spinner",  "std/Stack",
        "std/Stat",      "std/StatusDot",     "std/Steps",    "std/Table",
        "std/Tabs",      "std/Text",          "std/Timer",    "std/Switch",
        "std/Toggle",    "std/Tokens",        "std/Toolbar",
        // Not claimed yet, so they take the server's layout honestly: Form and
        // the other editors, Menu/Switch/Pagination/Calendar/SelectableCards,
        // Carousel/ScrollArea/Dialog/Popover/TabbedPage/Tree, pictures and
        // Delta, NestApp, Cosmos.
    };
    for (const char* known : kNative)
        if (type == known) return true;
    return false;
}

// A live part: a node whose data comes from a query run as the reader.
inline bool is_live(const Node& n) {
    if (n.type == "std/Query" || n.type == "std/Delta") return true;
    if (n.type == "meta/Diff" || n.type == "meta/Task" ||
        n.type == "meta/Session" || n.type == "meta/Person" ||
        n.type == "meta/Artifact" || n.type == "meta/Sev" ||
        n.type == "meta/Oncall" || n.type == "meta/Approval" ||
        n.type == "meta/Decision")
        return prop_bool(n, "live", true);
    return false;
}

// ---- except paths -----------------------------------------------------------
//
// A path is steps joined by dots; `name[]` stands for each item of that
// array. An except is "any value", or a list of values compared as JSON. A
// node is excepted when any value at the path is one the except names; a null
// value is never one, and a path that reaches no value excepts nothing.

struct Except {
    std::string path;
    std::optional<std::vector<Json>> values;  // absent = any value
};

inline bool except_matches(const Json& props, const Except& except) {
    std::vector<const Json*> at{&props};
    std::string_view path = except.path;
    while (!path.empty()) {
        const std::size_t dot = path.find('.');
        std::string_view step = path.substr(0, dot);
        path = dot == std::string_view::npos ? "" : path.substr(dot + 1);
        const bool each =
            step.size() > 2 && step.substr(step.size() - 2) == "[]";
        if (each) step = step.substr(0, step.size() - 2);
        std::vector<const Json*> next;
        for (const Json* v : at) {
            if (!v->is_object() || !v->contains(std::string(step))) continue;
            const Json& found = v->at(std::string(step));
            if (each) {
                if (found.is_array())
                    for (const Json& item : found) next.push_back(&item);
            } else {
                next.push_back(&found);
            }
        }
        at = std::move(next);
        if (at.empty()) return false;
    }
    for (const Json* v : at) {
        if (v->is_null()) continue;
        if (!except.values) return true;
        for (const Json& named : *except.values)
            if (!named.is_null() && *v == named) return true;
    }
    return false;
}

// The props Hanabi does not draw yet on kinds it claims. A node that sets one
// climbs the ladder instead of losing the prop in silence.
inline const std::vector<Except>& excepts_for(std::string_view type) {
    static const std::map<std::string, std::vector<Except>> kExcepts = {
        // A Vega spec is a charting language of its own; the layout's table
        // of the same rows is the honest stand-in.
        {"std/Chart", {{"spec", std::nullopt}}},
        // The decision card is its own surface, not an artifact row.
        {"meta/Artifact", {{"decision", std::nullopt}}},
    };
    static const std::vector<Except> kNone;
    const auto it = kExcepts.find(std::string(type));
    return it == kExcepts.end() ? kNone : it->second;
}

inline bool excepted(const Node& n) {
    for (const Except& e : excepts_for(n.type))
        if (except_matches(n.props, e)) return true;
    return false;
}

// ---- controls ---------------------------------------------------------------

// Whether every tap this answering control offers can name its instance and
// event. A link button and a disabled button ask for neither; a layout
// button carries its host's mapping. Answering controls are all or nothing:
// a row that cannot send one of its buttons drops a rung whole.
inline bool control_can_send(const Node& n) {
    if (n.type == "std/Actions") {
        const Json& buttons = prop(n, "buttons");
        if (!buttons.is_array() || buttons.empty()) return false;
        for (const Json& b : buttons) {
            if (!b.is_object()) return false;
            if (field_bool(b, "disabled")) continue;
            if (href_ok(field_string(b, "href"))) continue;
            if (n.button_event(field_string(b, "id"))) continue;
            if (n.instance.empty()) return false;
        }
        return true;
    }
    if (n.type == "std/Confirm" || n.type == "std/Select" ||
        n.type == "std/Form" || n.type == "std/Switch" ||
        n.type == "std/Pagination" || n.type == "std/Calendar" ||
        n.type == "std/SelectableCards")
        return !n.instance.empty();
    if (n.type == "std/Menu") {
        const Json& items = prop(n, "items");
        if (!items.is_array() || items.empty()) return false;
        for (const Json& item : items)
            if (!href_ok(field_string(item, "href")) && n.instance.empty())
                return false;
        return true;
    }
    if (n.type == "std/ClickableCard" || n.type == "std/EmptyState")
        return true;  // a display first; its action is judged below
    return true;
}

inline bool is_answering_control(std::string_view type) {
    return type == "std/Actions" || type == "std/Confirm" ||
           type == "std/Select" || type == "std/Form" || type == "std/Switch" ||
           type == "std/Menu" || type == "std/Pagination" ||
           type == "std/Calendar" || type == "std/SelectableCards";
}

// A display that also offers an action Hanabi cannot send from here: it keeps
// its data natively and counts as a fallen control for the door.
inline bool display_action_fell(const Node& n) {
    if (n.instance.empty()) {
        if (n.type == "std/Table" && prop(n, "rowAction").is_object())
            return true;
        if (n.type == "std/Callout" && prop(n, "action").is_object())
            return true;
        if (n.type == "std/ClickableCard" && !href_ok(prop_string(n, "href")))
            return true;
        if (n.type == "std/KeyValue") {
            const Json& rows = prop(n, "rows");
            if (rows.is_array())
                for (const Json& r : rows)
                    if (field(r, "button").is_object()) return true;
        }
        if (n.type == "std/ItemList") {
            const Json& items = prop(n, "items");
            if (items.is_array())
                for (const Json& item : items)
                    if (field(item, "buttons").is_array() ||
                        field(item, "menu").is_array())
                        return true;
        }
        if (n.type == "std/EmptyState") {
            const Json& actions = prop(n, "actions");
            if (actions.is_array())
                for (const Json& a : actions)
                    if (!href_ok(field_string(a, "href"))) return true;
        }
    }
    return false;
}

// ---- the plan
// ----------------------------------------------------------------

struct Planned {
    Node node;  // the piece as written (layout left on it)
    Rung rung = Rung::Text;
    std::string path;             // "", "0/2", "l/1" -- where it sits
    bool fallen = false;          // this piece itself fell
    bool fallen_control = false;  // ... and it was asking for something
    // The pieces to draw inside this one. On the layout rung this is the
    // layout's own plan with the node's real children standing where the
    // layout marked them; on the text rung it is the children, still
    // climbing; natively it is the element children a container draws.
    std::vector<Planned> children;
    // Text children in place, for a container that mixes words and pieces:
    // (position among `children`, the words). Text kinds read their own.
    std::vector<std::pair<std::size_t, std::string>> words;
};

struct CardPlan {
    Planned root;
    bool door = false;
    bool door_answers = false;
    // Rung counts by registry key, for the log line. Names and counts only,
    // never content.
    std::map<std::string, std::array<int, 3>> rungs;
};

namespace ladder_detail {
inline bool shows_something(const Planned& p) {
    if (p.rung == Rung::Text) {
        if (p.node.own && !p.node.own->empty()) return true;
        if (!text_children(p.node).empty()) return true;
    } else {
        const std::string& t = p.node.type;
        const bool bare_container =
            t == "std/Stack" || t == "std/Section" || t == "std/Grid" ||
            t == "std/Children" ||
            (t == "std/Card" && prop_string(p.node, "title").empty() &&
             prop_string(p.node, "subtitle").empty());
        if (!bare_container) return true;
        if (!p.words.empty()) return true;
    }
    for (const Planned& child : p.children)
        if (shows_something(child)) return true;
    return false;
}

struct Planner {
    Capabilities caps;
    std::map<std::string, std::array<int, 3>> rungs;

    void count(const Planned& p) {
        rungs[p.node.type][p.rung == Rung::Native   ? 0
                           : p.rung == Rung::Layout ? 1
                                                    : 2]++;
    }

    // The element children of `n`, planned, with its words kept in place.
    void plan_children(const Node& n, const std::string& path, Planned& out) {
        std::size_t index = 0;
        for (const auto& child : n.children) {
            if (child.is_text) {
                if (!child.text.empty())
                    out.words.emplace_back(out.children.size(), child.text);
            } else if (child.node) {
                out.children.push_back(plan(
                    *child.node, path.empty()
                                     ? std::to_string(index)
                                     : path + "/" + std::to_string(index)));
            } else {
                Planned bad;
                bad.node.type = "std/Children";
                bad.rung = Rung::Text;
                bad.fallen = true;
                bad.path = path;
                out.children.push_back(std::move(bad));
            }
            ++index;
        }
    }

    // A layout, planned, with `host`'s real children standing at its one
    // children mark -- or after the layout when it carries no mark.
    Planned plan_layout(const Node& layout, const Node& host,
                        const std::string& path, bool& placed) {
        if (layout.type == "std/Children") {
            placed = true;
            Planned out;
            out.node.type = "std/Stack";
            out.rung = Rung::Native;
            out.path = path;
            plan_children(host, path, out);
            return out;
        }
        Planned out = plan(layout, path, &host, &placed);
        return out;
    }

    Planned plan(const Node& n, const std::string& path,
                 const Node* layout_host = nullptr,
                 bool* layout_placed = nullptr) {
        Planned out;
        out.node = n;
        out.path = path;
        const bool live = is_live(n);
        const bool can_native =
            claims_native(n.type) && !excepted(n) &&
            (!live || caps.broker || n.type != "std/Query") &&
            (!is_answering_control(n.type) || control_can_send(n));
        if (can_native) {
            out.rung = Rung::Native;
            if (display_action_fell(n)) out.fallen = out.fallen_control = true;
            if (live && !caps.broker && n.type != "std/Query")
                out.fallen = true;
            // A Query's children are its row template, planned again per row
            // once the broker answers; planning them here would count rungs
            // nobody drew and doors nobody needs.
            if (n.type != "std/Query") {
                if (layout_host) {
                    std::size_t index = 0;
                    for (const auto& child : n.children) {
                        if (child.is_text) {
                            if (!child.text.empty())
                                out.words.emplace_back(out.children.size(),
                                                       child.text);
                        } else if (child.node) {
                            out.children.push_back(
                                plan_layout(*child.node, *layout_host,
                                            path + "/" + std::to_string(index),
                                            *layout_placed));
                        }
                        ++index;
                    }
                } else {
                    plan_children(n, path, out);
                }
            }
            count(out);
            return out;
        }
        if (n.layout && !(live && !caps.broker && n.type == "std/Query")) {
            bool placed = false;
            Planned layout = plan_layout(
                *n.layout, n, path.empty() ? "l" : path + "/l", placed);
            if (shows_something(layout)) {
                out.rung = Rung::Layout;
                out.fallen = n.layout_partial;
                out.fallen_control = n.layout_partial && n.control;
                out.children.push_back(std::move(layout));
                if (!placed) {
                    Planned rest;
                    rest.node.type = "std/Stack";
                    rest.rung = Rung::Native;
                    plan_children(n, path, rest);
                    if (!rest.children.empty() || !rest.words.empty())
                        out.children.push_back(std::move(rest));
                }
                count(out);
                return out;
            }
            // A layout showing nothing of its own gives way to the text.
        }
        out.rung = Rung::Text;
        out.fallen = true;
        out.fallen_control = n.control;
        plan_children(n, path, out);
        count(out);
        return out;
    }
};

inline void collect_fallen(const Planned& p, bool& door, bool& answers) {
    if (p.fallen) {
        door = true;
        answers = answers || p.fallen_control;
    }
    for (const Planned& child : p.children)
        collect_fallen(child, door, answers);
}
}  // namespace ladder_detail

// One card, planned. The root takes the emit's instance when the tree did
// not name it, so a root control can always say which node its tap sends.
inline CardPlan plan_card(Node tree, const std::string& root_instance,
                          Capabilities caps) {
    if (tree.instance.empty()) tree.instance = root_instance;
    ladder_detail::Planner planner{caps, {}};
    CardPlan out;
    out.root = planner.plan(tree, "");
    out.rungs = std::move(planner.rungs);
    ladder_detail::collect_fallen(out.root, out.door, out.door_answers);
    return out;
}

// The log line for one card: how many pieces of each kind landed on each
// rung. Names and counts only.
inline std::string rung_log(const CardPlan& plan) {
    std::string out = "[element]";
    for (const auto& [type, counts] : plan.rungs)
        out += " " + type + "=" + std::to_string(counts[0]) + "/" +
               std::to_string(counts[1]) + "/" + std::to_string(counts[2]);
    if (plan.door) out += plan.door_answers ? " door=answer" : " door=open";
    return out;
}

// Where the door goes: a pinned card's own place, a saved artifact's viewer
// when that address is https on an internal host, else the session.
inline std::string door_url(std::string_view placement,
                            std::string_view instance,
                            std::string_view session_page,
                            std::string_view artifact_url) {
    if (placement == "pinned" && !instance.empty() && !session_page.empty())
        return std::string(session_page) +
               "?dock=element:" + std::string(instance);
    if (!artifact_url.empty() && artifact_url.rfind("https://", 0) == 0) {
        const std::string_view rest = artifact_url.substr(8);
        const std::string_view host = rest.substr(0, rest.find('/'));
        const auto ends = [host](std::string_view suffix) {
            return host.size() >= suffix.size() &&
                   host.substr(host.size() - suffix.size()) == suffix;
        };
        if (ends("internalmeta.com") || ends("internalfb.com") ||
            ends("meta.com"))
            return std::string(artifact_url);
    }
    return std::string(session_page);
}

inline const char* door_label(bool answers) {
    return answers ? "Answer in web" : "Open in web";
}

// The caption over a card: [Card · harvest], but [Acme.Widget · gadget]
// for a collection Hanabi doesn't own. Dropping the collection renamed
// the element, and a reader meeting Widget alone can't tell whose it is.
inline std::string caption(std::string_view type, std::string_view instance) {
    std::string kind(type);
    if (kind.rfind("std/", 0) == 0)
        kind = kind.substr(4);
    else {
        std::replace(kind.begin(), kind.end(), '/', '.');
        if (!kind.empty() && kind[0] >= 'a' && kind[0] <= 'z')
            kind[0] = static_cast<char>(kind[0] - 'a' + 'A');
    }
    return "[" + kind +
           (instance.empty() ? "" : " \xc2\xb7 " + std::string(instance)) +
           "]";
}

// Plans, kept by session, instance, revision and tree hash: a re-emit replans,
// a redraw does not, and two sessions never share a card by accident.
struct PlanCache {
    struct Key {
        std::string session, instance;
        std::uint64_t revision = 0, hash = 0;
        bool broker = false;
        bool operator<(const Key& o) const {
            return std::tie(session, instance, revision, hash, broker) <
                   std::tie(o.session, o.instance, o.revision, o.hash,
                            o.broker);
        }
    };
    std::map<Key, std::shared_ptr<const CardPlan>> plans;
    std::vector<Key> order;

    std::shared_ptr<const CardPlan> plan(const std::string& session,
                                         const std::string& instance,
                                         std::uint64_t revision,
                                         std::string_view bytes,
                                         Capabilities caps) {
        const Key key{session, instance, revision, tree_hash(bytes),
                      caps.broker};
        if (const auto it = plans.find(key); it != plans.end())
            return it->second;
        const auto tree = tree_from_string(bytes);
        if (!tree || !annotated(*tree))
            return nullptr;  // EL-17 keeps the old reading
        auto made =
            std::make_shared<const CardPlan>(plan_card(*tree, instance, caps));
        if (plans.size() >= 128) {
            plans.erase(order.front());
            order.erase(order.begin());
        }
        plans[key] = made;
        order.push_back(key);
        return made;
    }
};

inline PlanCache& plan_cache() {
    static PlanCache cache;
    return cache;
}

}  // namespace api::elements
