#pragma once

// Cards a chat message can carry beside its words.
//
// A provider message may hold a `widgets` array: quick-reply choices, a
// compact HTML widget the assistant wrote, list and agenda cards, places,
// pictures to pick from, an idea with a build button, a control that moves
// this app, a finished small app, and kinds this build has never heard of.
// Nothing in that array is dropped for being unfamiliar. An unknown kind
// keeps its title and its readable fields and draws as a plain structured
// card, because a card that vanishes leaves the reader wondering what the
// words around it were pointing at.
//
// The wire is tolerant whether we like it or not. Muse's published clients
// read {"widget_id", "kind", "title"?, "data", "state"?, "fallback_text"?},
// data and state sometimes arrive as JSON-encoded strings, state wraps its
// values in {"version", "data"}, and hotel rows nest their price. The HTML
// kind isn't in the published gadget SDK at all, so this reader also takes a
// widget whose data simply carries `html`, under whatever kind name it came
// with. Guessing narrower than that would work right up until the first real
// card arrived spelled the other way.
//
// This header owns the parse, the height arithmetic both the measure pass
// and the draw share, the small state store a widget's checklist survives in,
// and the navigation policy for the sandboxed web view. It draws nothing.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"

namespace hanabi::chat_widgets {

using json = nlohmann::json;

inline constexpr std::size_t kHtmlCap = 1u << 20;      // 1 MB of HTML, no more
inline constexpr std::size_t kStateCap = 256u << 10;   // a checklist, not a database
inline constexpr std::size_t kWidgetsPerMessage = 16;
inline constexpr std::size_t kRowsPerCard = 12;
inline constexpr std::size_t kFieldsPerCard = 10;

enum class Kind {
    Choices, Html, List, Agenda, Places, Pictures, Idea, Control, Space,
    Structured,  // known-but-plain and wholly unknown alike
};

struct Row {
    std::string glyph;     // link, reply, calendar, mail, place, travel, plain
    std::string title;
    std::string subtitle;
    std::string detail;    // the third line, when there is one
    std::string url;       // a link row's address
    std::string reply;     // words a tap sends, when the row answers
    bool warning = false;  // an agenda item that needs attention
};

struct Picture {
    std::string label;
    std::string path;  // local only; a remote picture is never fetched to draw a card
    std::string url;
};

struct Widget {
    std::string id;
    std::string wire_kind;
    Kind kind = Kind::Structured;
    std::string title;
    std::string subtitle;
    std::string fallback;
    std::string html;         // empty when the cap refused it
    bool html_too_big = false;
    std::string state_json;   // the widget's own values, "{}" when none came
    std::int64_t version = 0; // the server's state version, for saves
    float declared_h = 0.0f;  // a height the widget named, before it measures itself
    std::vector<std::string> options;
    std::string selected;     // a choice already answered, whoever answered it
    std::vector<Row> rows;
    std::vector<std::pair<std::string, std::string>> fields;
    std::vector<Picture> pictures;
    bool multi = false;
    std::string action_label; // Build, Open, Settings, ...
    std::string action_text;  // words the action sends
    std::string action_url;
    std::string action_target;  // a control's destination, as the wire spelled it
    std::string base;           // the provider's loopback root, filled in at load
    std::string raw;            // the widget as JSON, so nothing is silently lost
};

inline std::string lowered(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
inline bool holds(const std::string& s, const char* part) {
    return s.find(part) != std::string::npos;
}

// --- Reading the wire -------------------------------------------------------

inline std::string text_of(const json& node, std::initializer_list<const char*> keys) {
    if (!node.is_object()) return {};
    for (const char* key : keys) {
        auto it = node.find(key);
        if (it == node.end()) continue;
        if (it->is_string()) {
            std::string v = it->get<std::string>();
            if (!v.empty() && v != "null") return v;
        } else if (it->is_number()) {
            return it->dump();
        }
    }
    return {};
}

// Data and state can arrive JSON-encoded, which every published client
// already copes with. One place copes here.
inline json node_of(const json& value) {
    if (value.is_object() || value.is_array()) return value;
    if (value.is_string()) {
        json parsed = json::parse(value.get<std::string>(), nullptr, false);
        if (parsed.is_object() || parsed.is_array()) return parsed;
    }
    return json::object();
}
inline json member(const json& node, const char* key) {
    if (!node.is_object()) return json();
    auto it = node.find(key);
    return it == node.end() ? json() : *it;
}

inline std::string human_key(const std::string& key) {
    std::string out;
    for (std::size_t i = 0; i < key.size(); ++i) {
        const char c = key[i];
        if (c == '_' || c == '-') { if (!out.empty()) out.push_back(' '); continue; }
        if (std::isupper(static_cast<unsigned char>(c)) && !out.empty() && out.back() != ' ')
            out.push_back(' ');
        out.push_back(out.empty() || out.back() == ' '
                          ? static_cast<char>(std::toupper(static_cast<unsigned char>(c)))
                          : c);
    }
    return out;
}

// A scalar worth putting on a card. Identifiers, addresses and blobs aren't
// reading matter, and a structured card that prints them reads like a dump.
inline bool readable_field(const std::string& key, const json& value) {
    const std::string k = lowered(key);
    for (const char* skip : {"id", "_id", "url", "html", "slug", "token", "key",
                             "image", "path", "icon", "color", "colour", "type",
                             "kind", "status_code", "version", "fallback"})
        if (k == skip || (k.size() > 3 && k.rfind(skip) == k.size() - std::string(skip).size() &&
                          std::string(skip)[0] == '_'))
            return false;
    if (holds(k, "url") || holds(k, "html") || holds(k, "token")) return false;
    if (value.is_string()) {
        const std::string v = value.get<std::string>();
        return !v.empty() && v.size() <= 240 && !holds(v, "://");
    }
    return value.is_number() || value.is_boolean();
}

inline std::string scalar_text(const json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_boolean()) return value.get<bool>() ? "Yes" : "No";
    if (value.is_number_float()) {
        const double d = value.get<double>();
        if (d == std::floor(d) && std::abs(d) < 1e15)
            return std::to_string(static_cast<long long>(d));
    }
    return value.dump();
}

inline std::string join_some(std::initializer_list<std::string> parts,
                             const char* sep = " \xc2\xb7 ") {
    std::string out;
    for (const std::string& p : parts) {
        if (p.empty()) continue;
        if (!out.empty()) out += sep;
        out += p;
    }
    return out;
}

// One row of a list, whatever family it came from. Travel rows spell their
// facts their own way -- a hotel nests its price, a flight names two ends and
// a time -- and the reader wants the same three lines out of all of them.
inline Row row_of(const json& item, const std::string& family) {
    Row row;
    if (item.is_string()) { row.title = item.get<std::string>(); row.glyph = "plain"; return row; }
    if (!item.is_object()) return row;
    const std::string kind = lowered(text_of(item, {"kind", "type", "row_type", "icon"}));
    row.url = text_of(item, {"url", "link", "href", "booking_url", "maps_url"});
    row.reply = text_of(item, {"reply", "reply_text", "message", "send_text",
                               "prompt", "action_text"});
    if (const json action = node_of(member(item, "action")); action.is_object()) {
        const std::string what = lowered(text_of(action, {"kind", "type"}));
        if (row.url.empty()) row.url = text_of(action, {"url", "link", "href"});
        if (row.reply.empty() && (holds(what, "message") || holds(what, "reply") ||
                                  holds(what, "send") || what.empty()))
            row.reply = text_of(action, {"text", "message", "reply", "prompt"});
    }
    row.warning = member(item, "warning") == true || member(item, "warn") == true ||
                  holds(lowered(text_of(item, {"state", "status", "tone", "severity"})),
                        "warn") ||
                  holds(lowered(text_of(item, {"state", "status", "tone", "severity"})),
                        "conflict") ||
                  holds(lowered(text_of(item, {"state", "status", "tone", "severity"})),
                        "delay");
    row.title = text_of(item, {"title", "name", "label", "headline", "subject",
                               "place", "hotel_name", "airline", "carrier", "summary"});
    const std::string from = text_of(item, {"from", "origin", "departure", "depart",
                                            "from_airport", "start_location"});
    const std::string to = text_of(item, {"to", "destination", "arrival", "arrive",
                                          "to_airport", "end_location"});
    if (row.title.empty() && (!from.empty() || !to.empty()))
        row.title = join_some({from, to}, " \xe2\x86\x92 ");
    std::string price = text_of(item, {"price_text", "fare", "total", "cost"});
    if (price.empty()) {
        const json p = node_of(member(item, "total_price"));
        const std::string amount = text_of(p, {"amount", "value"});
        if (!amount.empty()) {
            const std::string cur = text_of(p, {"currency"});
            price = (cur == "USD" || cur.empty() ? "$" : cur + " ") + amount + " total";
        } else if (member(item, "price").is_number()) {
            price = "$" + scalar_text(member(item, "price"));
        } else {
            price = text_of(item, {"price"});
        }
    }
    row.subtitle = text_of(item, {"subtitle", "sublabel", "description", "detail",
                                  "room_name", "address", "when", "time", "date",
                                  "sender", "from_name", "location"});
    if (row.subtitle.empty() || !price.empty()) {
        const std::string when = join_some(
            {text_of(item, {"departure_time", "departs", "start", "start_time",
                            "check_in", "pickup", "date"}),
             text_of(item, {"arrival_time", "arrives", "end", "end_time",
                            "check_out", "dropoff"})}, " \xe2\x80\x93 ");
        row.subtitle = join_some({row.subtitle, when == row.subtitle ? "" : when, price});
    }
    row.detail = text_of(item, {"third_line", "tertiary", "caption", "note", "notes",
                                "rating_text", "duration", "stops", "cabin", "snippet",
                                "preview", "distance", "category"});
    if (row.detail.empty() && member(item, "rating").is_number())
        row.detail = "\xe2\x98\x85 " + scalar_text(member(item, "rating"));
    if (holds(kind, "calendar") || holds(kind, "event") || family == "agenda")
        row.glyph = "calendar";
    else if (holds(kind, "mail") || holds(kind, "email") || holds(kind, "message_row"))
        row.glyph = "mail";
    else if (holds(kind, "place") || holds(kind, "map") || family == "places")
        row.glyph = "place";
    else if (family == "travel" || holds(kind, "flight") || holds(kind, "hotel") ||
             holds(kind, "train") || holds(kind, "car_rental") || holds(kind, "ferry"))
        row.glyph = "travel";
    else if (!row.reply.empty() && (holds(kind, "reply") || holds(kind, "message") ||
                                    holds(kind, "send") || row.url.empty()))
        row.glyph = "reply";
    else if (!row.url.empty())
        row.glyph = "link";
    else
        row.glyph = "plain";
    if (row.glyph == "calendar" && row.subtitle.empty())
        row.subtitle = text_of(item, {"start", "start_time", "when", "date"});
    return row;
}

inline std::vector<Row> rows_of(const json& data, const std::string& family) {
    static const char* kArrays[] = {
        "items", "rows", "entries", "events", "hotels", "flights", "experiences",
        "cars", "car_rentals", "rentals", "trains", "buses", "ferries", "results",
        "places", "markers", "pins", "days", "links", "products", "messages",
        "appointments", "stops", "options_list", "cards",
    };
    std::vector<Row> out;
    const auto take = [&](const json& list) {
        for (const json& item : list) {
            if (out.size() >= kRowsPerCard) return;
            // A day of an agenda can nest its own items. Flatten one level,
            // wearing the day as the first row, rather than losing the day.
            const json nested = member(item, "items").is_array() ? member(item, "items")
                                                                  : member(item, "events");
            Row row = row_of(item, family);
            if (!row.title.empty() || nested.is_array()) out.push_back(row);
            if (nested.is_array() && family == "agenda")
                for (const json& child : nested) {
                    if (out.size() >= kRowsPerCard) return;
                    Row held = row_of(child, family);
                    if (!held.title.empty()) out.push_back(held);
                }
        }
    };
    if (data.is_array()) { take(data); return out; }
    for (const char* key : kArrays)
        if (member(data, key).is_array() && !member(data, key).empty()) {
            take(member(data, key));
            if (!out.empty()) return out;
        }
    // An array under a name nobody taught us is still the card's content.
    if (data.is_object())
        for (const auto& [key, value] : data.items())
            if (value.is_array() && !value.empty() && value[0].is_object()) {
                take(value);
                if (!out.empty()) return out;
            }
    return out;
}

inline Widget widget_of(const json& held, std::size_t index) {
    Widget w;
    w.raw = held.dump();
    w.wire_kind = text_of(held, {"kind", "type"});
    w.id = text_of(held, {"widget_id", "id"});
    if (w.id.empty()) w.id = "widget-" + std::to_string(index);
    w.base = text_of(held, {"hanabi_base"});
    const json data = node_of(member(held, "data"));
    const json state = node_of(member(held, "state"));
    const json values = member(state, "data").is_object() ? node_of(member(state, "data"))
                                                           : state;
    w.version = member(state, "version").is_number()
                    ? member(state, "version").get<std::int64_t>() : 0;
    w.state_json = values.is_object() ? values.dump() : "{}";
    if (w.state_json.size() > kStateCap) w.state_json = "{}";
    w.fallback = text_of(held, {"fallback_text", "fallback"});
    if (w.fallback.empty()) w.fallback = text_of(data, {"fallback_text", "fallback"});
    w.title = text_of(held, {"title", "name"});
    if (w.title.empty())
        w.title = text_of(data, {"title", "name", "headline", "display_name", "label",
                                 "question", "location"});
    w.subtitle = text_of(data, {"subtitle", "description", "summary", "caption",
                                "detail", "body", "text"});
    if (w.subtitle == w.title) w.subtitle.clear();
    if (member(data, "height").is_number())
        w.declared_h = member(data, "height").get<float>();
    else if (member(held, "height").is_number())
        w.declared_h = member(held, "height").get<float>();

    const std::string k = lowered(w.wire_kind);
    w.html_too_big = member(data, "html_too_big") == true;
    std::string html = text_of(data, {"html", "document", "markup", "source_html"});
    if (html.empty()) html = text_of(held, {"html", "document", "markup"});
    if (html.empty() && (holds(k, "html") || holds(k, "custom") || holds(k, "interactive")))
        html = text_of(data, {"source", "code", "content"});
    if (!html.empty() && (holds(html, "<") && holds(html, ">"))) {
        if (html.size() > kHtmlCap) w.html_too_big = true;
        else w.html = html;
    }

    const auto fields = [&](std::initializer_list<const char*> skip = {}) {
        if (!data.is_object()) return;
        for (const auto& [key, value] : data.items()) {
            if (w.fields.size() >= kFieldsPerCard) return;
            if (key == "title" || key == "name" || key == "subtitle" ||
                key == "description" || key == "summary" || key == "body" ||
                key == "text" || key == "caption")
                continue;
            bool skipped = false;
            for (const char* s : skip) skipped = skipped || key == s;
            if (!skipped && readable_field(key, value))
                w.fields.emplace_back(human_key(key), scalar_text(value));
        }
    };

    if (k == "option" || k == "options" || holds(k, "quick_reply") ||
        (holds(k, "choice") && member(data, "options").is_array())) {
        w.kind = Kind::Choices;
        const json list = member(data, "options").is_array() ? member(data, "options")
                                                              : member(data, "choices");
        if (list.is_array())
            for (const json& option : list) {
                if (w.options.size() >= 8) break;
                const std::string label = option.is_string()
                                              ? option.get<std::string>()
                                              : text_of(option, {"label", "text", "title", "value"});
                if (!label.empty() && label.size() <= 512) w.options.push_back(label);
            }
        // Link buttons ride beside the labels in the published shape.
        const json actions = member(data, "option_actions");
        if (actions.is_array())
            for (const json& a : actions) {
                Row row = row_of(a, "plain");
                if (!row.title.empty() && !row.url.empty()) w.rows.push_back(row);
            }
        w.selected = text_of(values, {"selectedText", "selected", "choice"});
        if (w.options.empty() && w.rows.empty()) { w.kind = Kind::Structured; fields(); }
        return w;
    }
    if (!w.html.empty() || w.html_too_big) {
        w.kind = Kind::Html;
        if (w.title.empty()) w.title = "Interactive";
        return w;
    }
    if (k == "space_build_completed" || holds(k, "space_build") ||
        (holds(k, "space") && !text_of(data, {"space_slug", "slug"}).empty())) {
        w.kind = Kind::Space;
        const std::string slug = text_of(data, {"space_slug", "slug"});
        if (w.title.empty() || w.title == slug)
            w.title = text_of(data, {"display_name", "name"});
        if (w.title.empty()) w.title = slug;
        w.subtitle = text_of(data, {"description", "summary"});
        w.action_label = "Open";
        w.action_url = text_of(data, {"space_url", "url"});
        if (w.action_url.empty() && !w.base.empty() && !slug.empty())
            w.action_url = w.base + "/spaces/" + slug + "/index.html";
        if (text_of(data, {"construction_status"}) == "failed") {
            w.action_label.clear();
            w.subtitle = "This Space didn't finish building.";
        }
        return w;
    }
    if (holds(k, "image") || member(data, "images").is_array()) {
        const json list = member(data, "images").is_array() ? member(data, "images")
                                                             : member(data, "pictures");
        if (list.is_array() && !list.empty()) {
            w.kind = Kind::Pictures;
            w.multi = member(data, "multi") == true || member(data, "multi_select") == true ||
                      member(data, "multiple") == true;
            for (const json& p : list) {
                if (w.pictures.size() >= 4) break;
                Picture held_p;
                held_p.label = text_of(p, {"label", "title", "name", "caption", "alt"});
                held_p.path = text_of(p, {"local_path", "path", "image_path"});
                held_p.url = text_of(p, {"url", "image_url", "src"});
                if (held_p.label.empty())
                    held_p.label = "Picture " + std::to_string(w.pictures.size() + 1);
                w.pictures.push_back(held_p);
            }
            if (w.title.empty()) w.title = "Pick a picture";
            return w;
        }
    }
    if (holds(k, "agenda") || holds(k, "week_ahead") || holds(k, "schedule") ||
        holds(k, "calendar") || holds(k, "trip_plan") || holds(k, "itinerary")) {
        w.kind = Kind::Agenda;
        w.rows = rows_of(data, "agenda");
        if (w.title.empty()) w.title = "Agenda";
        if (w.rows.empty()) fields();
        return w;
    }
    if (holds(k, "map") || holds(k, "place") || member(data, "markers").is_array() ||
        member(data, "places").is_array()) {
        w.kind = Kind::Places;
        w.rows = rows_of(data, "places");
        if (w.rows.empty()) {
            Row row = row_of(data, "places");
            if (!row.title.empty()) w.rows.push_back(row);
        }
        // Coordinates become a Maps link, so a marker is still somewhere to go.
        const auto link = [](const json& node, Row& row) {
            if (!row.url.empty()) return;
            const std::string lat = text_of(node, {"lat", "latitude"});
            const std::string lon = text_of(node, {"lng", "lon", "longitude"});
            if (!lat.empty() && !lon.empty())
                row.url = "https://maps.apple.com/?ll=" + lat + "," + lon;
        };
        const json list = member(data, "places").is_array() ? member(data, "places")
                          : member(data, "markers").is_array() ? member(data, "markers")
                                                               : member(data, "items");
        if (list.is_array())
            for (std::size_t i = 0; i < std::min(list.size(), w.rows.size()); ++i)
                link(list[i], w.rows[i]);
        if (w.title.empty()) w.title = "Places";
        return w;
    }
    if (holds(k, "idea")) {
        w.kind = Kind::Idea;
        if (w.title.empty()) w.title = "An idea";
        w.action_label = text_of(data, {"action_label", "button", "cta"});
        if (w.action_label.empty()) w.action_label = "Build this";
        w.action_text = text_of(data, {"build_prompt", "prompt", "reply", "message"});
        if (w.action_text.empty()) w.action_text = "Build it: " + w.title;
        return w;
    }
    if (holds(k, "navigation") || holds(k, "ui_control") || k == "nav" ||
        holds(k, "app_control") || holds(k, "open_screen")) {
        w.kind = Kind::Control;
        w.action_target = text_of(data, {"target", "destination", "screen", "action",
                                         "control", "setting", "route"});
        w.action_url = text_of(data, {"url"});
        w.action_label = text_of(data, {"action_label", "button", "label"});
        if (w.action_label.empty())
            w.action_label = w.title.empty() ? human_key(w.action_target) : w.title;
        if (w.title.empty()) w.title = w.action_label;
        return w;
    }
    const bool travel = holds(k, "flight") || holds(k, "hotel") || holds(k, "experience") ||
                        holds(k, "car_rental") || holds(k, "rental") || holds(k, "train") || holds(k, "_bus") || holds(k, "buses") ||
                        holds(k, "ferry") || holds(k, "travel") || holds(k, "booking");
    if (travel || holds(k, "list") || holds(k, "results") || holds(k, "shopping") ||
        holds(k, "cart") || holds(k, "links") || member(data, "items").is_array() ||
        member(data, "rows").is_array() || member(data, "hotels").is_array()) {
        w.rows = rows_of(data, travel ? "travel" : "plain");
        if (!w.rows.empty()) {
            w.kind = Kind::List;
            if (holds(k, "hotel") && (w.title.empty() || w.title == text_of(data, {"location"})))
                w.title = "Hotels in " + text_of(data, {"location"});
            const json trip = node_of(member(data, "trip"));
            if (w.subtitle.empty())
                w.subtitle = join_some({text_of(trip, {"check_in"}),
                                        text_of(trip, {"check_out"})}, " to ");
            if (w.subtitle == " to ") w.subtitle.clear();
            if (w.title.empty()) w.title = human_key(w.wire_kind);
            return w;
        }
    }
    // Everything else, including kinds nobody has taught us: the title it
    // came with, its rows if it has any, its readable fields, and its own
    // fallback words. Weather, scores, a briefing, an approval, a connector
    // -- all readable, none dropped.
    w.kind = Kind::Structured;
    w.rows = rows_of(data, "plain");
    fields();
    if (w.title.empty())
        w.title = w.wire_kind.empty() ? "Card" : human_key(w.wire_kind);
    w.action_url = text_of(data, {"url", "link"});
    if (!w.action_url.empty()) w.action_label = "Open";
    return w;
}

inline std::vector<Widget> parse(const std::string& widgets_json) {
    std::vector<Widget> out;
    if (widgets_json.empty()) return out;
    const json held = json::parse(widgets_json, nullptr, false);
    if (!held.is_array()) return out;
    for (const json& item : held) {
        if (out.size() >= kWidgetsPerMessage) break;
        if (item.is_object()) out.push_back(widget_of(item, out.size()));
    }
    return out;
}

// Parsing a card every frame would put JSON on the scroll path. The source
// string is the key, held weakly by its own hash and size, and the cache is
// small enough that a long chat can't turn it into a second transcript.
inline const std::vector<Widget>& cached(const std::string& widgets_json) {
    static std::mutex mu;
    static std::map<std::string, std::vector<Widget>> held;
    static const std::vector<Widget> none;
    if (widgets_json.empty()) return none;
    std::lock_guard<std::mutex> lock(mu);
    const std::string key = std::to_string(std::hash<std::string>{}(widgets_json)) +
                            "/" + std::to_string(widgets_json.size());
    auto it = held.find(key);
    if (it != held.end()) return it->second;
    if (held.size() >= 64) held.clear();
    return held.emplace(key, parse(widgets_json)).first->second;
}

// --- Heights, shared by the measure and the draw ----------------------------

inline constexpr float kCardTop = 8.0f;
inline constexpr float kCardGap = 8.0f;
inline constexpr float kPad = 12.0f;
inline constexpr float kTitleH = 20.0f;
inline constexpr float kSubH = 32.0f;
inline constexpr float kRowH = 46.0f;
inline constexpr float kFieldH = 20.0f;
inline constexpr float kActionH = 36.0f;
inline constexpr float kChipH = 32.0f;
inline constexpr float kPictureH = 92.0f;
inline constexpr float kHtmlDefaultH = 240.0f;

inline float card_width(float available) {
    return std::clamp(available, 160.0f, 560.0f);
}

// Chips wrap by an estimate both passes use, so they agree even when the
// estimate is a little generous. A label too long for the card gets its own
// row and ellipsizes there rather than pushing the card wider.
inline float chip_width(const std::string& label, float inner) {
    return std::min(inner, 24.0f + 7.2f * static_cast<float>(label.size()));
}
inline std::vector<std::vector<std::size_t>> chip_rows(const Widget& w, float inner) {
    std::vector<std::vector<std::size_t>> rows;
    float used = 0.0f;
    for (std::size_t i = 0; i < w.options.size(); ++i) {
        const float width = chip_width(w.options[i], inner);
        if (rows.empty() || (used > 0.0f && used + 8.0f + width > inner)) {
            rows.push_back({});
            used = 0.0f;
        }
        used += (used > 0.0f ? 8.0f : 0.0f) + width;
        rows.back().push_back(i);
    }
    return rows;
}

inline float height(const Widget& w, float available, float reported_html_h = 0.0f) {
    const float inner = card_width(available) - 2.0f * kPad;
    if (w.kind == Kind::Html) {
        if (w.html_too_big) return kPad + kTitleH + kSubH + kPad;
        const float body = reported_html_h > 0.0f ? reported_html_h
                           : w.declared_h > 0.0f ? w.declared_h : kHtmlDefaultH;
        return kPad + kTitleH + 4.0f + std::clamp(body, 40.0f, 1200.0f) + kPad;
    }
    if (w.kind == Kind::Choices) {
        float h = kPad;
        if (!w.title.empty()) h += kTitleH + 4.0f;
        const auto rows = chip_rows(w, inner);
        h += static_cast<float>(rows.size()) * (kChipH + 8.0f);
        h += static_cast<float>(w.rows.size()) * kRowH;
        if (!w.selected.empty()) h += 22.0f;
        return h + kPad;
    }
    float h = kPad + kTitleH;
    if (!w.subtitle.empty()) h += 2.0f + kSubH;
    if (w.kind == Kind::Pictures) {
        h += 8.0f + kPictureH + 8.0f + kActionH;
    } else {
        if (!w.rows.empty()) h += 6.0f + static_cast<float>(w.rows.size()) * kRowH;
        if (!w.fields.empty()) h += 6.0f + static_cast<float>(w.fields.size()) * kFieldH;
        if (w.rows.empty() && w.fields.empty() && !w.fallback.empty()) h += 6.0f + kSubH;
        if (!w.action_label.empty()) h += 8.0f + kActionH;
    }
    return h + kPad;
}

// --- State that survives scroll and restart ---------------------------------
//
// One small file per widget under the reader's config directory, keyed by a
// hash of the chat and the widget id so a widget id can't name a path. The
// Muse bridge uses the same directory and the same keying for its loopback
// state endpoint, which is what lets a state save reach Muse's machine when
// there's a bridge to carry it and simply stay local when there isn't.

inline std::string state_key(const std::string& session, const std::string& widget_id) {
    // FNV-1a, spelled the same way in the bridge. Not security; a filename.
    std::uint64_t h = 1469598103934665603ull;
    const std::string whole = session + "\x1f" + widget_id;
    for (const unsigned char c : whole) { h ^= c; h *= 1099511628211ull; }
    char out[17];
    std::snprintf(out, sizeof out, "%016llx", static_cast<unsigned long long>(h));
    return out;
}

inline std::filesystem::path state_dir() {
    if (const char* named = std::getenv("HANABI_WIDGET_STATE_DIR");
        named != nullptr && *named != '\0')
        return named;
    if (const char* config = std::getenv("HANABI_MUSE_CONFIG_DIR");
        config != nullptr && *config != '\0')
        return std::filesystem::path(config) / "widget-state";
    const char* home = std::getenv("HOME");
    if (home == nullptr || *home == '\0') return {};
    return std::filesystem::path(home) / ".config" / "hanabi" / "widget-state";
}

inline std::map<std::string, std::string>& state_cache() {
    static std::map<std::string, std::string> held;
    return held;
}
inline std::mutex& state_mu() { static std::mutex mu; return mu; }

// The saved values, or the ones the widget arrived with. Read once per
// widget per launch; after that the cache is the truth and the file follows.
inline std::string load_state(const std::string& key, const std::string& arrived) {
    std::lock_guard<std::mutex> lock(state_mu());
    auto& cache = state_cache();
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    std::string held = arrived.empty() ? "{}" : arrived;
    const std::filesystem::path dir = state_dir();
    if (!dir.empty()) {
        std::ifstream in(dir / (key + ".json"), std::ios::binary);
        std::string body((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
        const json parsed = json::parse(body, nullptr, false);
        if (parsed.is_object()) {
            const json values = member(parsed, "state");
            if (values.is_object()) held = values.dump();
        }
    }
    cache[key] = held;
    return held;
}

inline bool save_state(const std::string& key, const std::string& widget_id,
                       const std::string& state_json, std::int64_t version = 0) {
    if (state_json.size() > kStateCap) return false;
    const json parsed = json::parse(state_json, nullptr, false);
    if (!parsed.is_object()) return false;
    {
        std::lock_guard<std::mutex> lock(state_mu());
        state_cache()[key] = parsed.dump();
    }
    const std::filesystem::path dir = state_dir();
    if (dir.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) return false;
    std::filesystem::permissions(dir, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace, ec);
    const std::filesystem::path held = dir / ("." + key + ".held");
    {
        std::ofstream out(held, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << json{{"widget_id", widget_id}, {"version", version},
                    {"state", parsed}}.dump();
        out.flush();
        if (!out) return false;
    }
    std::filesystem::permissions(
        held, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
        std::filesystem::perm_options::replace, ec);
    std::filesystem::rename(held, dir / (key + ".json"), ec);
    return !ec;
}

// Heights the HTML widgets measured themselves at, and whether one moved
// since the transcript last laid out. A moved height invalidates geometry
// once, not once a frame.
inline std::map<std::string, float>& reported_heights() {
    static std::map<std::string, float> held;
    return held;
}
inline std::atomic<bool>& heights_dirty() { static std::atomic<bool> held{false}; return held; }
inline float reported_height(const std::string& key) {
    std::lock_guard<std::mutex> lock(state_mu());
    auto& held = reported_heights();
    auto it = held.find(key);
    return it == held.end() ? 0.0f : it->second;
}
inline void report_height(const std::string& key, float px) {
    px = std::clamp(px, 40.0f, 1200.0f);
    std::lock_guard<std::mutex> lock(state_mu());
    float& held = reported_heights()[key];
    if (std::abs(held - px) > 1.0f) { held = px; heights_dirty() = true; }
}

inline float stack_height(const std::string& session, const std::string& widgets_json,
                          float available) {
    const auto& widgets = cached(widgets_json);
    if (widgets.empty()) return 0.0f;
    float h = kCardTop;
    for (const Widget& w : widgets)
        h += height(w, available, reported_height(state_key(session, w.id))) + kCardGap;
    return h - kCardGap;
}

// --- The sandbox line -------------------------------------------------------
//
// A widget is content an assistant wrote, not a page the reader chose. It
// gets its own markup and nothing else: no network, no cookies, no files, no
// form submission, no windows. The native host enforces this with a content
// rule list and a navigation policy; the policy itself lives here so a test
// can hold it still without a window.

inline bool navigation_allowed(const std::string& url, bool form_submit) {
    if (form_submit) return false;
    return url == "about:blank" || url == "about:srcdoc" || url.empty();
}

// Block every load WebKit will tell a rule about. The document itself is
// handed over as a string, so nothing legitimate needs the network.
inline const char* content_rules() {
    // One rule per scheme: WebKit's rule compiler doesn't take disjunctions,
    // and a list that fails to compile blocks nothing at all.
    return "["
           "{\"trigger\":{\"url-filter\":\"^https?:.*\"},\"action\":{\"type\":\"block\"}},"
           "{\"trigger\":{\"url-filter\":\"^wss?:.*\"},\"action\":{\"type\":\"block\"}},"
           "{\"trigger\":{\"url-filter\":\"^ftp:.*\"},\"action\":{\"type\":\"block\"}},"
           "{\"trigger\":{\"url-filter\":\"^file:.*\"},\"action\":{\"type\":\"block\"}}"
           "]";
}

// The bridge a widget sees. Three verbs, no thread, no token, no files, and
// the state it arrived with already inside so its first paint is right.
inline std::string bridge_script(const std::string& state_json) {
    const json parsed = json::parse(state_json, nullptr, false);
    const std::string safe = parsed.is_object() ? parsed.dump() : "{}";
    return "(() => {"
           "let state = " + safe + ";"
           "const send = (m) => { try { return window.webkit.messageHandlers."
           "hanabiWidget.postMessage(m); } catch (e) { return Promise.resolve(); } };"
           "const api = {"
           " getState: () => JSON.parse(JSON.stringify(state)),"
           " setState: (next) => { state = (next && typeof next === 'object') ? next : {};"
           "   return send({kind:'state', state: state}); },"
           " reportHeight: (px) => send({kind:'height', height: Number(px) || 0}),"
           "};"
           "window.hanabiWidget = Object.freeze(api);"
           "window.widget = window.hanabiWidget;"
           "const measure = () => { const h = Math.ceil(Math.max("
           "document.documentElement ? document.documentElement.scrollHeight : 0,"
           "document.body ? document.body.scrollHeight : 0));"
           " if (h > 0) api.reportHeight(h); };"
           "document.addEventListener('DOMContentLoaded', measure);"
           "window.addEventListener('load', measure);"
           "if (window.ResizeObserver) { const ro = new ResizeObserver(measure);"
           " document.addEventListener('DOMContentLoaded', () => {"
           "  if (document.body) ro.observe(document.body); }); }"
           "document.addEventListener('submit', (e) => e.preventDefault(), true);"
           "})();";
}

// --- Where the transcript wants web views this frame ------------------------

struct Mount {
    std::string key;        // state key; one web view per widget per chat
    std::string widget_id;
    std::string title;
    std::string html;
    std::string state_json;
    std::string base;       // loopback root for the state save, may be empty
    std::int64_t version = 0;
    float x = 0, y = 0, w = 0, h = 0;              // the widget's own rect
    float clip_x = 0, clip_y = 0, clip_w = 0, clip_h = 0;  // the transcript's
};

inline std::vector<Mount>& frame_mounts() {
    static std::vector<Mount> held;
    return held;
}

}  // namespace hanabi::chat_widgets
