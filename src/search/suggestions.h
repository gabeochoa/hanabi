#pragma once

// Search suggestions, from what is being typed at the END of the query.
//
// The popover is one of the whole help surface for the grammar (there is
// no operator reference UI), so each operator carries its one line. The
// suggested values are narrower than the grammar on purpose: has: offers
// what this client can answer, is: offers the four a reader reaches for,
// and space: has no value suggestions at all. Completion understands
// comma lists and completes the trailing segment.
//
// Value lists preselect row zero so Return completes immediately;
// operator-name lists start unselected, so Return still opens a result
// until the reader arrows or points in. That distinction is in the
// result, not re-decided by the renderer.

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../core/sidebar_query.h"

namespace hanabi::search {

struct Suggestion {
    std::string token;   // what the row says, e.g. "is:unread"
    std::string detail;  // one line, for operator names
    std::string query;   // the whole query after choosing it
};

struct SuggestionList {
    std::vector<Suggestion> rows;
    bool values = false;  // preselect row zero
    bool history = false;  // recent searches, with their own heading
};

// Recent searches, newest first. A query joins the list only when a hit
// opens, so the half-typed forms a reader passed through never become
// history. The list stays short enough to read at a glance, and choosing
// an old search moves it to the front rather than keeping both spellings
// of the same intent.
inline constexpr std::size_t kSearchHistoryMax = 12;
inline constexpr std::size_t kSearchHistoryQueryMax = 240;

inline std::string trimmed_query(std::string_view query) {
    while (!query.empty() && (query.front() == ' ' || query.front() == '\t'))
        query.remove_prefix(1);
    while (!query.empty() && (query.back() == ' ' || query.back() == '\t' ||
                              query.back() == '\n' || query.back() == '\r'))
        query.remove_suffix(1);
    return std::string(query);
}

inline std::vector<std::string> normalized_history(
    const std::vector<std::string>& queries) {
    std::vector<std::string> out;
    for (const std::string& raw : queries) {
        const std::string query = trimmed_query(raw);
        if (query.empty() || query.size() > kSearchHistoryQueryMax ||
            query.find_first_of("\n\r") != std::string::npos)
            continue;
        const std::string low = sidebar_query::lowered_str(query);
        if (std::any_of(out.begin(), out.end(), [&](const std::string& held) {
                return sidebar_query::lowered_str(held) == low;
            }))
            continue;
        out.push_back(query);
        if (out.size() == kSearchHistoryMax) break;
    }
    return out;
}

inline std::vector<std::string> remembered(
    const std::vector<std::string>& history, std::string_view query) {
    std::vector<std::string> next{std::string(query)};
    next.insert(next.end(), history.begin(), history.end());
    return normalized_history(next);
}

// Recent searches belong to the empty field. Once something is typed
// the arrows and Return belong to the results and the operator help,
// and a history row standing between the reader and the first hit
// would take keys the search already promised elsewhere.
inline SuggestionList history_suggestions(
    std::string_view query, const std::vector<std::string>& history) {
    SuggestionList out;
    if (!trimmed_query(query).empty()) return out;
    for (const std::string& held : normalized_history(history)) {
        out.rows.push_back({held, "", held});
        if (out.rows.size() >= 8) break;
    }
    out.history = !out.rows.empty();
    return out;
}

struct SuggestionContext {
    std::vector<std::string> sections;  // shelf and section labels
    std::vector<std::string> tags;
    std::vector<std::string> people;  // participants, "me" is added
    bool people_known = false;
    bool tags_known = false;
};

inline const std::vector<std::pair<std::string_view, std::string_view>>&
operator_help() {
    static const std::vector<std::pair<std::string_view, std::string_view>> help = {
        {"in:", "a room or a section"},
        {"from:", "who it is from"},
        {"before:", "earlier than a date"},
        {"after:", "later than a date"},
        {"on:", "on one day"},
        {"during:", "within a week or month"},
        {"within:", "in the last 3, 7 or 30 days"},
        {"has:", "humans, images, links, code"},
        {"is:", "unread, pinned, archived, running"},
        {"tag:", "a conversation tag"},
        {"space:", "a Space"},
    };
    return help;
}

inline SuggestionList suggestions(std::string_view query,
                                  const SuggestionContext& ctx) {
    SuggestionList out;
    if (query.empty() || query.back() == ' ' || query.back() == '\t') return out;
    const std::size_t space = query.find_last_of(" \t");
    const std::string head =
        space == std::string_view::npos ? "" : std::string(query.substr(0, space + 1));
    std::string tail = space == std::string_view::npos
                           ? std::string(query)
                           : std::string(query.substr(space + 1));
    // An unquoted `during:last we...` is one value being typed across the
    // space, so the tail reaches back for it.
    std::string carried;
    if (space != std::string_view::npos) {
        const std::string_view before = query.substr(0, space);
        const std::size_t cut = before.find_last_of(" \t");
        const std::string prev = cut == std::string_view::npos
                                     ? std::string(before)
                                     : std::string(before.substr(cut + 1));
        const std::string low = sidebar_query::lowered_str(prev);
        for (const std::string_view op : {"during:", "before:", "after:", "on:"})
            if (low == std::string(op) + "last" || low == std::string(op) + "this") {
                carried = prev + " ";
                tail = carried + tail;
            }
    }
    const std::string base = carried.empty()
                                 ? head
                                 : std::string(query.substr(0, query.size() - tail.size()));
    const bool negated = tail.size() > 1 && tail[0] == '-';
    const std::string body = negated ? tail.substr(1) : tail;
    const std::size_t colon = body.find(':');

    if (colon == std::string::npos) {
        // Operator names need at least two letters and match by prefix.
        const std::string low = sidebar_query::lowered_str(body);
        if (low.size() < 2 ||
            !std::all_of(low.begin(), low.end(),
                         [](char c) { return (c >= 'a' && c <= 'z') || c == '_'; }))
            return out;
        for (const auto& [token, detail] : operator_help()) {
            if (token.substr(0, low.size()) != low) continue;
            const std::string full = (negated ? "-" : "") + std::string(token);
            out.rows.push_back({full, std::string(detail), base + full});
            if (out.rows.size() >= 8) break;
        }
        return out;
    }

    const std::string op = sidebar_query::lowered_str(std::string_view(body).substr(0, colon));
    if (!sidebar_query::known_operator(op)) return out;
    std::string typed = body.substr(colon + 1);
    // Complete the trailing comma segment, keeping the rest of the list.
    std::string kept;
    if (const std::size_t comma = typed.rfind(','); comma != std::string::npos) {
        kept = typed.substr(0, comma + 1);
        typed = typed.substr(comma + 1);
    }
    const std::string low = sidebar_query::lowered_str(typed);
    std::vector<std::string> values;
    if (op == "in") {
        if (typed.empty() || typed[0] != '#') values = ctx.sections;
    } else if (op == "tag") {
        if (ctx.tags_known) values = ctx.tags;
    } else if (op == "from") {
        if (ctx.people_known) {
            values = {"me"};
            values.insert(values.end(), ctx.people.begin(), ctx.people.end());
        }
    } else if (op == "before" || op == "after" || op == "on" || op == "during") {
        // A carried "last "/"this " narrows to the three spans it can mean.
        if (!carried.empty()) {
            const std::string which =
                sidebar_query::lowered_str(carried).find("last") != std::string::npos
                    ? "last " : "this ";
            values = {which + "week", which + "month", which + "year"};
        } else {
            values = {"today", "yesterday", "this week", "last week",
                      "this month", "last month", "this year", "last year"};
        }
    } else if (op == "within") values = {"3d", "7d", "30d"};
    else if (op == "has") values = {"link", "diff", "issue", "code", "node", "children"};
    else if (op == "is") values = {"unread", "pinned", "archived", "running"};
    else if (op == "state")
        values = {"working", "waiting", "blocked", "done", "failed"};
    else if (op == "attention") values = {"concerned", "review"};
    else if (op == "origin" || op == "source")
        values = {"web", "cli", "automation", "slack", "chat", "tasks"};
    // space: deliberately has none.

    out.values = true;
    const std::string typed_full = carried.empty() ? low
        : sidebar_query::lowered_str(body.substr(colon + 1));
    for (const std::string& v : values) {
        const std::string vlow = sidebar_query::lowered_str(v);
        if (!typed_full.empty() && vlow.substr(0, typed_full.size()) != typed_full &&
            sidebar_query::squashed(vlow).substr(0, sidebar_query::squashed(typed_full).size()) !=
                sidebar_query::squashed(typed_full))
            continue;
        if (vlow == typed_full) continue;
        // A value with a space stays readable when the grammar consumes it
        // (dates) and is quoted otherwise.
        std::string written = v;
        if (v.find(' ') != std::string::npos && op != "during" && op != "before" &&
            op != "after" && op != "on")
            written = "\"" + v + "\"";
        const std::string full = (negated ? "-" : "") + op + ":" + kept + written;
        out.rows.push_back({full, "", base + full + " "});
        if (out.rows.size() >= 8) break;
    }
    if (out.rows.empty()) out.values = false;
    return out;
}

}  // namespace hanabi::search
