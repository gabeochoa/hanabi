#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::md_table_ops {

using Rows = std::vector<std::vector<std::string>>;

inline constexpr int kRowCap = 50;

struct Cap {
    int shown = 0;
    int hidden = 0;
};

inline Cap cap_rows(int total, bool expanded, int cap = kRowCap) {
    Cap c;
    if (total <= 0) return c;
    const int body = total - 1;
    if (expanded || body <= cap) {
        c.shown = total;
        return c;
    }
    c.shown = 1 + cap;
    c.hidden = body - cap;
    return c;
}

inline std::string more_rows_label(int hidden) {
    return std::to_string(hidden) + (hidden == 1 ? " more row" : " more rows");
}

inline std::string escape_pipes(std::string_view cell) {
    std::string out;
    out.reserve(cell.size());
    for (char c : cell) {
        if (c == '|') out += "\\|";
        else if (c == '\n') out += ' ';
        else out += c;
    }
    return out;
}

inline std::string to_markdown(const Rows& rows) {
    if (rows.empty()) return {};
    std::size_t cols = 0;
    for (const auto& r : rows) cols = r.size() > cols ? r.size() : cols;
    if (cols == 0) return {};
    std::string out;
    const auto line = [&](const std::vector<std::string>& r) {
        out += "|";
        for (std::size_t i = 0; i < cols; ++i) {
            out += " ";
            out += i < r.size() ? escape_pipes(r[i]) : std::string();
            out += " |";
        }
        out += "\n";
    };
    line(rows[0]);
    out += "|";
    for (std::size_t i = 0; i < cols; ++i) out += " --- |";
    out += "\n";
    for (std::size_t ri = 1; ri < rows.size(); ++ri) line(rows[ri]);
    return out;
}

inline std::string to_tsv(const Rows& rows) {
    std::string out;
    for (const auto& r : rows) {
        for (std::size_t i = 0; i < r.size(); ++i) {
            if (i) out += '\t';
            for (char c : r[i]) out += (c == '\t' || c == '\n') ? ' ' : c;
        }
        out += '\n';
    }
    return out;
}

inline std::string escape_html(std::string_view cell) {
    std::string out;
    out.reserve(cell.size());
    for (char c : cell) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else out += c;
    }
    return out;
}

// A table another app can paste as a table, not as words that happen to
// contain angle brackets. The styling is deliberately plain -- collapsed
// borders and cell padding -- because the destination's own document
// decides fonts and colours; cell text is escaped so a cell can never
// become markup of its own.
inline std::string to_html(const Rows& rows) {
    if (rows.empty()) return {};
    std::size_t cols = 0;
    for (const auto& r : rows) cols = r.size() > cols ? r.size() : cols;
    if (cols == 0) return {};
    std::string out =
        "<table style=\"border-collapse:collapse\">\n";
    const auto row = [&](const std::vector<std::string>& r, const char* tag) {
        out += "<tr>";
        for (std::size_t i = 0; i < cols; ++i) {
            out += "<";
            out += tag;
            out += " style=\"border:1px solid #888;padding:4px 8px;text-align:left\">";
            out += i < r.size() ? escape_html(r[i]) : std::string();
            out += "</";
            out += tag;
            out += ">";
        }
        out += "</tr>\n";
    };
    out += "<thead>";
    row(rows[0], "th");
    out += "</thead>\n<tbody>\n";
    for (std::size_t ri = 1; ri < rows.size(); ++ri) row(rows[ri], "td");
    out += "</tbody></table>\n";
    return out;
}

// One row's height from the most lines any cell in it takes. The header
// pads 6 either side of a 15pt line and a body row 4 either side of 16,
// which is the reference's 27 and 24 when nothing wraps -- and a header
// that wraps grows instead of truncating its column's name away.
inline float row_height(int lines, bool header, float line = 0.0f) {
    if (lines < 1) lines = 1;
    const float pitch = line > 0.0f ? line : header ? 15.0f : 16.0f;
    return (header ? 12.0f : 8.0f) + pitch * static_cast<float>(lines);
}

inline float natural_width(const Rows& rows, float charPx, float cellPad) {
    std::size_t cols = 0;
    for (const auto& r : rows) cols = r.size() > cols ? r.size() : cols;
    float total = 0.0f;
    for (std::size_t c = 0; c < cols; ++c) {
        std::size_t longest = 0;
        for (const auto& r : rows)
            if (c < r.size() && r[c].size() > longest) longest = r[c].size();
        total += static_cast<float>(longest) * charPx + cellPad;
    }
    return total;
}


// Body-row places in sorted order. Numbers sort as numbers, ties keep the
// agent's order, and empty cells sit last whichever way the arrow points.
inline std::vector<std::size_t> sorted_rows(const Rows& rows, std::size_t col,
                                            bool ascending) {
    std::vector<std::size_t> order;
    for (std::size_t i = 1; i < rows.size(); ++i) order.push_back(i);
    const auto cell = [&](std::size_t r) {
        return col < rows[r].size() ? std::string_view(rows[r][col]) : std::string_view{};
    };
    const auto number = [](std::string_view s, double& out) {
        if (s.empty()) return false;
        std::string clean;
        for (char c : s) if (c != ',' && c != '$' && c != '%') clean += c;
        char* end = nullptr;
        out = std::strtod(clean.c_str(), &end);
        return end != clean.c_str() && *end == '\0';
    };
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const auto x = cell(a), y = cell(b);
        if (x.empty() || y.empty()) return !x.empty() && y.empty();
        double nx = 0, ny = 0;
        int c = 0;
        if (number(x, nx) && number(y, ny)) c = nx < ny ? -1 : nx > ny ? 1 : 0;
        else c = x.compare(y);
        return ascending ? c < 0 : c > 0;
    });
    return order;
}

inline std::string_view trim_cell(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

// A separator row of a settled table: every cell is dashes with an optional
// alignment colon at either end. The old reading accepted any line of pipes,
// dashes and colons with a dash in it, so "|||-" and "| - | :" both counted.
// What a separator still arriving may show is ui/md_live.h's question, not
// this one's.
inline bool is_separator(std::string_view line) {
    if (line.find('|') == std::string_view::npos) return false;
    bool any = false;
    std::size_t start = 0;
    while (true) {
        const std::size_t bar = line.find('|', start);
        std::string_view cell = trim_cell(
            line.substr(start, bar == std::string_view::npos
                                   ? std::string_view::npos
                                   : bar - start));
        const bool outer = start == 0 || bar == std::string_view::npos;
        if (cell.empty()) {
            if (!outer) return false;
        } else {
            if (cell.starts_with(":")) cell.remove_prefix(1);
            if (cell.ends_with(":")) cell.remove_suffix(1);
            if (cell.empty() ||
                cell.find_first_not_of('-') != std::string_view::npos)
                return false;
            any = true;
        }
        if (bar == std::string_view::npos) break;
        start = bar + 1;
    }
    return any;
}

// Which table a sort or an expansion belongs to: its place in the reply and
// its whole header. The row count used to be in here, so every row that
// arrived renamed the table and silently threw the reader's sort away.
inline std::string table_key(const Rows& rows, int seg) {
    std::string k = "t" + std::to_string(seg) + ":";
    if (!rows.empty())
        for (const std::string& cell : rows[0]) {
            k += cell;
            k += '\0';
        }
    return k;
}

}
