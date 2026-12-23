#pragma once

// A markdown table's column alignment, read off its separator row (Issues
// iss-xxxx: "honor Markdown table column alignment"). Pure.
//
//   |:---|  left     |:---:|  center     |---:|  right     |---|  left (the default)
//
// One entry per cell of the separator row; a column past the end is Left.

#include <string>
#include <string_view>
#include <vector>

namespace hanabi::md_table {

enum class Align { Left, Center, Right };

inline std::string_view trim(std::string_view s) {
    const auto b = s.find_first_not_of(" \t");
    if (b == std::string_view::npos) return {};
    const auto e = s.find_last_not_of(" \t");
    return s.substr(b, e - b + 1);
}

inline std::vector<Align> alignments(std::string_view separator) {
    std::string_view line = trim(separator);
    if (!line.empty() && line.front() == '|') line.remove_prefix(1);
    if (!line.empty() && line.back() == '|') line.remove_suffix(1);
    std::vector<Align> out;
    std::size_t start = 0;
    while (start <= line.size()) {
        const std::size_t bar = line.find('|', start);
        const std::string_view cell = trim(line.substr(
            start, bar == std::string_view::npos ? std::string_view::npos
                                                 : bar - start));
        const bool l = !cell.empty() && cell.front() == ':';
        const bool r = cell.size() > 1 && cell.back() == ':';
        out.push_back(l && r ? Align::Center : (r ? Align::Right : Align::Left));
        if (bar == std::string_view::npos) break;
        start = bar + 1;
    }
    return out;
}

inline Align at(const std::vector<Align>& a, std::size_t col) {
    return col < a.size() ? a[col] : Align::Left;
}

}  // namespace hanabi::md_table
