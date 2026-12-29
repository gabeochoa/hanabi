#pragma once

// How a table column reads its figures, and how its rows sort.
//
// Ten formats: grouped numbers to two decimals in the locale's marks,
// K/M/B, dollars exact
// below a million, p-values to two significant digits with their stars,
// signed deltas with a true minus, intervals, durations, and a sparkline the
// renderer draws from the numbers this file hands back. Sorting puts numbers
// numerically, text with its numbers read as numbers, false before true, and
// empty cells last whichever way the arrow points; ties keep the agent's
// order. A cell that is exactly one time token sorts by the moment it names.
//
// Pure, so the unit tests pin every format without a table on screen.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "../api/element_time.h"
#include "../api/element_tree.h"
#include "../util/locale_format.h"

namespace hanabi::element_formats {

using api::elements::Json;

inline std::string grouped(double v, int decimals) {
    const bool negative = v < 0;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, std::fabs(v));
    std::string raw = buf;
    const std::size_t dot = raw.find('.');
    std::string whole = raw.substr(0, dot);
    std::string out = hanabi::locale_format::grouped_digits(whole);
    if (dot != std::string::npos) {
        std::string frac = raw.substr(dot + 1);
        while (!frac.empty() && frac.back() == '0') frac.pop_back();
        if (!frac.empty())
            out += hanabi::locale_format::facts().decimal + frac;
    }
    return negative && out != "0" ? "\xe2\x88\x92" + out : out;
}

inline std::string compact(double v) {
    const double a = std::fabs(v);
    if (a < 1000) return grouped(v, 2);
    const struct {
        double at;
        const char* suffix;
    } steps[] = {{1e9, "B"}, {1e6, "M"}, {1e3, "K"}};
    for (const auto& step : steps)
        if (a >= step.at) {
            std::string s = grouped(v / step.at, 1);
            return s + step.suffix;
        }
    return grouped(v, 2);
}

inline std::string usd(double v) {
    const bool negative = v < 0;
    const std::string body =
        std::fabs(v) < 1e6 ? grouped(std::fabs(v), 2) : compact(std::fabs(v));
    return (negative ? "\xe2\x88\x92$" : "$") + body;
}

inline std::string pvalue(double v) {
    if (!(v >= 0)) v = 0;
    std::string body;
    if (v == 0) {
        body = "0";
    } else if (v < 0.001) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.1e", v);  // two significant digits
        body = hanabi::locale_format::remark(buf, false);
    } else {
        // Two significant digits, plainly: 0.042, 0.13, 1
        const int places = v < 0.01 ? 4 : v < 0.1 ? 3 : 2;
        body = grouped(v, places);
    }
    if (v < 0.001)
        body += "***";
    else if (v < 0.01)
        body += "**";
    else if (v < 0.05)
        body += "*";
    return body;
}

// One cell as it reads. `format` is the column's, `unit` its unit word.
inline std::string cell_text(const Json& v, const std::string& format,
                             const std::string& unit = "") {
    using namespace api::elements;
    if (v.is_null()) return {};
    if (v.is_object()) return field_string(v, "text");
    if (format == "ci" && v.is_array() && v.size() >= 2) {
        const auto lo = finite_number(v[0]), hi = finite_number(v[1]);
        if (lo && hi)
            return "[" + grouped(*lo, 2) + ", " + grouped(*hi, 2) + "]";
    }
    if (v.is_array()) return {};  // a sparkline draws; its words are the copy's
    const auto n = finite_number(v);
    std::string out;
    if (n && (v.is_number() || format != "text")) {
        if (format == "number")
            out = grouped(*n, 2);
        else if (format == "compact")
            out = compact(*n);
        else if (format == "percent")
            out = grouped(*n * 100, 1) + "%";
        else if (format == "delta")
            out = (*n > 0 ? "+" : "") + grouped(*n, 2);
        else if (format == "pvalue")
            out = pvalue(*n);
        else if (format == "usd")
            out = usd(*n);
        else if (format == "duration")
            out = time::duration_text(*n);
        else if (format == "ci")
            out = grouped(*n, 2);
    }
    if (out.empty()) {
        if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
        out = string_of(v);
        return out;
    }
    if (!unit.empty() && format != "percent" && format != "usd" &&
        format != "duration")
        out += " " + unit;
    return out;
}

inline bool is_figure(const std::string& format) {
    return format == "number" || format == "compact" || format == "percent" ||
           format == "delta" || format == "ci" || format == "pvalue" ||
           format == "usd" || format == "duration";
}

inline bool sums(const std::string& format) {
    return format == "number" || format == "compact" || format == "usd" ||
           format == "duration" || format == "delta";
}

// ---- sorting
// -----------------------------------------------------------------

namespace detail {
// Text with its numbers read as numbers: "shard 2" before "shard 10".
inline int natural_compare(const std::string& a, const std::string& b) {
    std::size_t i = 0, j = 0;
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    while (i < a.size() && j < b.size()) {
        if (digit(a[i]) && digit(b[j])) {
            std::size_t ai = i, bj = j;
            while (i < a.size() && digit(a[i])) ++i;
            while (j < b.size() && digit(b[j])) ++j;
            std::string an = a.substr(ai, i - ai), bn = b.substr(bj, j - bj);
            an.erase(0, an.find_first_not_of('0'));
            bn.erase(0, bn.find_first_not_of('0'));
            if (an.size() != bn.size()) return an.size() < bn.size() ? -1 : 1;
            if (an != bn) return an < bn ? -1 : 1;
            continue;
        }
        const char ca =
            a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] + 32) : a[i];
        const char cb =
            b[j] >= 'A' && b[j] <= 'Z' ? static_cast<char>(b[j] + 32) : b[j];
        if (ca != cb) return ca < cb ? -1 : 1;
        ++i;
        ++j;
    }
    if (i == a.size() && j == b.size()) return 0;
    return i == a.size() ? -1 : 1;
}
inline bool empty_cell(const Json& v) {
    return v.is_null() ||
           (v.is_string() && v.get_ref<const std::string&>().empty()) ||
           (v.is_object() && api::elements::field_string(v, "text").empty());
}
}  // namespace detail

// -1, 0 or 1 for two cells in ascending order. Empty is handled by the
// caller, because empty stays last in both directions.
inline int compare_cells(const Json& a, const Json& b) {
    using namespace api::elements;
    if (a.is_string() && b.is_string()) {
        const auto ta = time::token_moment(a.get<std::string>());
        const auto tb = time::token_moment(b.get<std::string>());
        if (ta && tb) return *ta < *tb ? -1 : *ta > *tb ? 1 : 0;
    }
    const auto na = a.is_number() ? finite_number(a) : std::nullopt;
    const auto nb = b.is_number() ? finite_number(b) : std::nullopt;
    if (na && nb) return *na < *nb ? -1 : *na > *nb ? 1 : 0;
    if (a.is_boolean() && b.is_boolean())
        return a.get<bool>() == b.get<bool>() ? 0 : a.get<bool>() ? 1 : -1;
    if (na) return -1;
    if (nb) return 1;
    return detail::natural_compare(cell_text(a, "text"), cell_text(b, "text"));
}

// Row places in sorted order. Stable, so ties keep the agent's order, and
// empty cells sit last whichever way the arrow points.
inline std::vector<std::size_t> sorted_rows(const std::vector<Json>& rows,
                                            std::size_t column,
                                            bool ascending) {
    std::vector<std::size_t> order(rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i) order[i] = i;
    const auto cell = [column](const Json& row) -> Json {
        return row.is_array() && column < row.size() ? row[column] : Json();
    };
    std::stable_sort(
        order.begin(), order.end(), [&](std::size_t x, std::size_t y) {
            const Json a = cell(rows[x]), b = cell(rows[y]);
            const bool ea = detail::empty_cell(a), eb = detail::empty_cell(b);
            if (ea != eb) return eb;
            if (ea) return false;
            const int c = compare_cells(a, b);
            return ascending ? c < 0 : c > 0;
        });
    return order;
}

// ---- copies
// -------------------------------------------------------------------

inline std::string csv_cell(const std::string& s) {
    if (s.find_first_of(",\"\n") == std::string::npos) return s;
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"')
            out += "\"\"";
        else
            out += c;
    }
    return out + "\"";
}

// CSV from the values as written; Markdown from the cells as they read.
inline std::string table_csv(const std::vector<std::string>& cols,
                             const std::vector<Json>& rows) {
    std::string out;
    const auto line = [&out](const std::vector<std::string>& cells) {
        for (std::size_t i = 0; i < cells.size(); ++i)
            out += (i ? "," : "") + csv_cell(cells[i]);
        out += '\n';
    };
    if (!cols.empty()) line(cols);
    for (const Json& row : rows) {
        std::vector<std::string> cells;
        if (row.is_array())
            for (const Json& v : row)
                cells.push_back(v.is_object()
                                    ? api::elements::field_string(v, "text")
                                    : api::elements::string_of(v));
        line(cells);
    }
    return out;
}

inline std::string table_markdown(
    const std::vector<std::string>& cols,
    const std::vector<std::vector<std::string>>& rows) {
    std::string out;
    const auto line = [&out](const std::vector<std::string>& cells) {
        out += "|";
        for (const std::string& c : cells) {
            std::string s = c;
            for (char& ch : s)
                if (ch == '|' || ch == '\n') ch = ' ';
            out += " " + s + " |";
        }
        out += '\n';
    };
    if (!cols.empty()) {
        line(cols);
        line(std::vector<std::string>(cols.size(), "---"));
    }
    for (const auto& row : rows) line(row);
    return out;
}

}  // namespace hanabi::element_formats
