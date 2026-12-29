#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::changed_files {

enum class Mark { Written, Modified };

inline char letter(Mark m) { return m == Mark::Written ? 'W' : 'M'; }

inline std::string_view mark_tip(Mark m) {
    return m == Mark::Written
               ? "Written in full this session (the data cannot tell a new file from an overwrite)"
               : "Edited in place this session";
}

template <typename File>
Mark mark_of(const File& f) {
    bool allWhole = !f.edits.empty();
    for (const auto& e : f.edits)
        if (!e.writesWhole) allWhole = false;
    return allWhole ? Mark::Written : Mark::Modified;
}

enum class Group { Docs, Code, Tests };

inline std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

inline Group group_of(std::string_view path) {
    const std::string p = lower(path);
    const auto has = [&](std::string_view needle) { return p.find(needle) != std::string::npos; };
    const std::size_t slash = p.rfind('/');
    const std::string name = slash == std::string::npos ? p : p.substr(slash + 1);
    if (has("/test/") || has("/tests/") || p.rfind("test/", 0) == 0 || p.rfind("tests/", 0) == 0 ||
        has("_test.") || has(".test.") || has("/spec/") || p.rfind("spec/", 0) == 0 ||
        has("_spec.") || has(".spec.") || name.rfind("test_", 0) == 0)
        return Group::Tests;
    if (p.ends_with(".md") || p.ends_with(".txt") || p.ends_with(".rst") || p.ends_with(".adoc") ||
        has("docs/") || has("/doc/") || p.rfind("doc/", 0) == 0 || p.ends_with("readme") ||
        p.ends_with("changelog"))
        return Group::Docs;
    return Group::Code;
}

}
