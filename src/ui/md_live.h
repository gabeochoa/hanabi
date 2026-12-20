#pragma once

// What a reply that is still arriving may show.
//
// The settled parser is right to leave an unpaired marker visible: in a
// finished message "**unclosed" is what the author wrote. Mid-stream it is
// only what has arrived so far, and drawing it raw makes every bold phrase,
// code span and link flash its punctuation before it settles into itself.
// The same goes for a table header, which is a row of pipes until its
// separator completes.
//
// This rewrites the DISPLAY source of the last content line and nothing
// else. The message's own text is untouched, earlier lines keep the settled
// rules, and a fence is never rewritten -- code arriving is code.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::md_live {

namespace detail {

inline bool word_char(std::string_view s, std::size_t i) {
    if (i >= s.size()) return false;
    const unsigned char c = static_cast<unsigned char>(s[i]);
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') || c >= 0x80;
}

inline std::string_view trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

inline bool is_fence(std::string_view line) {
    return trimmed(line).starts_with("```");
}

inline bool web_url(std::string_view url) {
    return (url.starts_with("https://") && url.size() > 8) ||
           (url.starts_with("http://") && url.size() > 7);
}

// The cells of a pipe row, outer pipes dropped, the way the table renderer
// splits one.
inline std::vector<std::string_view> cells(std::string_view line) {
    std::vector<std::string_view> out;
    std::size_t start = 0;
    while (true) {
        const std::size_t bar = line.find('|', start);
        out.push_back(trimmed(line.substr(
            start, bar == std::string_view::npos ? std::string_view::npos
                                                 : bar - start)));
        if (bar == std::string_view::npos) break;
        start = bar + 1;
    }
    if (!out.empty() && out.front().empty()) out.erase(out.begin());
    if (!out.empty() && out.back().empty()) out.pop_back();
    return out;
}

// A separator, or the beginning of one: pipes, dashes, colons and spaces,
// with a dash in it somewhere.
inline bool separator_like(std::string_view line) {
    const std::string_view t = trimmed(line);
    if (!t.starts_with("|") || t.find('-') == std::string_view::npos)
        return false;
    for (const char c : t)
        if (c != '|' && c != '-' && c != ':' && c != ' ' && c != '\t')
            return false;
    return true;
}

// Complete enough to draw a grid from: closed on the right, one cell per
// header cell, and every cell a real separator cell. "|--" is none of
// those, and it used to pop the grid in mid-separator.
inline bool separator_complete(std::string_view line, std::size_t header_cells) {
    const std::string_view t = trimmed(line);
    if (!t.ends_with("|")) return false;
    const auto cs = cells(t);
    if (cs.empty() || cs.size() != header_cells) return false;
    for (std::string_view cell : cs) {
        if (cell.starts_with(":")) cell.remove_prefix(1);
        if (cell.ends_with(":")) cell.remove_suffix(1);
        if (cell.empty() || cell.find_first_not_of('-') != std::string_view::npos)
            return false;
    }
    return true;
}

// One line, with a dangling marker at its end tentatively closed or held.
// Paired markers are copied whole, so nothing earlier in the line changes.
inline std::string live_line(std::string_view line) {
    const std::size_t n = line.size();
    std::string out;
    out.reserve(n + 2);
    std::size_t i = 0;
    while (i < n) {
        const std::size_t mark = line.find_first_of("`*_[", i);
        if (mark == std::string_view::npos) {
            out += line.substr(i);
            break;
        }
        if (mark > i) {
            out += line.substr(i, mark - i);
            i = mark;
            continue;
        }
        if (line[i] == '[') {
            const std::size_t close = line.find("](", i + 1);
            if (close != std::string_view::npos && close > i + 1) {
                const std::size_t url_at = close + 2;
                const std::size_t end = line.find(')', url_at);
                if (end != std::string_view::npos &&
                    web_url(line.substr(url_at, end - url_at)) &&
                    line.substr(url_at, end - url_at).find(' ') ==
                        std::string_view::npos) {
                    out += line.substr(i, end + 1 - i);  // a finished link
                    i = end + 1;
                    continue;
                }
                if (end == std::string_view::npos) {
                    // The label is the reader's; the half-written address
                    // behind it is not, and it is not a link yet either.
                    if (!out.empty() && out.back() == '!') out.pop_back();
                    out += line.substr(i + 1, close - i - 1);
                    return out;
                }
            } else if (line.find(']', i + 1) == std::string_view::npos) {
                if (!out.empty() && out.back() == '!') out.pop_back();
                out += live_line(line.substr(i + 1));
                return out;
            } else if (line.find(']', i + 1) == n - 1) {
                // "[the report]" with the address still to come.
                if (!out.empty() && out.back() == '!') out.pop_back();
                out += line.substr(i + 1, n - i - 2);
                return out;
            }
            out += line.substr(i, 1);
            ++i;
            continue;
        }
        if (line[i] == '`') {
            const std::size_t close = line.find('`', i + 1);
            if (close != std::string_view::npos && close > i + 1) {
                out += line.substr(i, close + 1 - i);
                i = close + 1;
                continue;
            }
            if (close == std::string_view::npos) {
                if (i + 1 >= n) return out;  // a lone tick, held
                out += line.substr(i);
                out += '`';
                return out;
            }
            out += line.substr(i, 1);
            ++i;
            continue;
        }
        bool handled = false;
        for (const std::string_view d :
             {std::string_view("**"), std::string_view("__")}) {
            if (line.compare(i, 2, d) != 0) continue;
            if (d[0] == '_' && i > 0 && word_char(line, i - 1)) break;
            const std::size_t close = line.find(d, i + 2);
            if (close != std::string_view::npos && close > i + 2 &&
                !(d[0] == '_' && word_char(line, close + 2))) {
                out += line.substr(i, close + 2 - i);
                i = close + 2;
            } else if (close == std::string_view::npos) {
                if (i + 2 >= n) return out;  // the marker alone, held
                out += d;
                out += live_line(line.substr(i + 2));
                out += d;
                return out;
            } else {
                break;
            }
            handled = true;
            break;
        }
        if (handled) continue;
        const char d = line[i];
        if ((d == '*' || d == '_') && i + 1 < n && line[i + 1] != ' ' &&
            !(d == '_' && i > 0 && word_char(line, i - 1))) {
            std::size_t close = line.find(d, i + 1);
            while (close != std::string_view::npos && d == '_' &&
                   word_char(line, close + 1))
                close = line.find(d, close + 1);
            if (close != std::string_view::npos && close > i + 1) {
                out += line.substr(i, close + 1 - i);
                i = close + 1;
                continue;
            }
            if (close == std::string_view::npos) {
                out += d;
                out += live_line(line.substr(i + 1));
                out += d;
                return out;
            }
        }
        out += line.substr(i, 1);
        ++i;
    }
    return out;
}

}  // namespace detail

// The display source for a body that is still arriving.
inline std::string live_body(std::string_view body) {
    // A fence still open owns everything after it, and code is not
    // punctuation to tidy.
    bool in_fence = false;
    std::vector<std::pair<std::size_t, std::size_t>> lines;  // [start, end)
    for (std::size_t start = 0; start <= body.size();) {
        const std::size_t nl = body.find('\n', start);
        const std::size_t end =
            nl == std::string_view::npos ? body.size() : nl;
        lines.emplace_back(start, end);
        if (detail::is_fence(body.substr(start, end - start)))
            in_fence = !in_fence;
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    if (in_fence) return std::string(body);

    // The last line with anything on it: a delta that ends on a newline has
    // still left its marker dangling on the line before.
    std::size_t last = lines.size();
    while (last > 0 &&
           detail::trimmed(body.substr(lines[last - 1].first,
                                       lines[last - 1].second -
                                           lines[last - 1].first))
               .empty())
        --last;
    if (last == 0) return std::string(body);
    --last;
    const auto line_of = [&](std::size_t k) {
        return body.substr(lines[k].first, lines[k].second - lines[k].first);
    };

    // A table that has not earned its grid yet. Holding the header (and a
    // half-written separator with it) costs the reader a beat; drawing it
    // costs them a row of raw pipes that then jumps into a table.
    std::size_t keep = lines.size();
    if (detail::separator_like(line_of(last)) && last > 0 &&
        detail::trimmed(line_of(last - 1)).starts_with("|")) {
        if (!detail::separator_complete(
                line_of(last), detail::cells(line_of(last - 1)).size()))
            keep = last - 1;
    } else if (detail::trimmed(line_of(last)).starts_with("|")) {
        // A header on its own, unless the line above already made this a
        // body row of a table that stands.
        bool in_table = false;
        for (std::size_t k = last; k > 0; --k) {
            if (detail::separator_like(line_of(k - 1))) {
                in_table = true;
                break;
            }
            if (!detail::trimmed(line_of(k - 1)).starts_with("|")) break;
        }
        if (!in_table) keep = last;
    }
    if (keep != lines.size()) {
        std::string out(body.substr(0, lines[keep].first));
        while (!out.empty() && out.back() == '\n') out.pop_back();
        return out;
    }

    std::string out(body.substr(0, lines[last].first));
    out += detail::live_line(line_of(last));
    out += body.substr(lines[last].second);
    return out;
}

}  // namespace hanabi::md_live
