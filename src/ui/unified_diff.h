#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hanabi::unified_diff {

enum class Kind { Header, Hunk, Added, Removed, Context, Marker };

struct Line {
    Kind kind;
    std::string text;
    // File line numbers from the hunk header; 0 where the patch doesn't
    // say (headers, markers, and the side a change has no line on).
    int old_no = 0;
    int new_no = 0;
};

// "@@ -12,7 +14,9 @@ ..." -> {12, 14}; a count may be left off, and a
// header this can't read gives {0, 0} rather than a guessed number.
inline std::pair<int, int> hunk_starts(std::string_view line) {
    const auto number_after = [&](char sign) {
        const std::size_t at = line.find(sign);
        if (at == std::string_view::npos) return 0;
        int n = 0;
        std::size_t i = at + 1;
        if (i >= line.size() || line[i] < '0' || line[i] > '9') return 0;
        while (i < line.size() && line[i] >= '0' && line[i] <= '9')
            n = n * 10 + (line[i++] - '0');
        return n;
    };
    return {number_after('-'), number_after('+')};
}

struct File {
    std::string old_path;
    std::string new_path;
    int additions = 0;
    int deletions = 0;
    std::string title() const {
        if (!new_path.empty() && new_path != "/dev/null") return new_path;
        if (!old_path.empty() && old_path != "/dev/null") return old_path;
        return {};
    }
};

struct Parse {
    bool ok = false;
    std::vector<File> files;
    std::vector<Line> lines;
    int additions = 0;
    int deletions = 0;
    std::string title() const {
        if (files.size() == 1 && !files.front().title().empty()) return files.front().title();
        if (files.size() > 1) return std::to_string(files.size()) + " files";
        return "Code changes";
    }
};

inline std::string strip_path_prefix(std::string_view p) {
    std::string_view v = p;
    const std::size_t tab = v.find('\t');
    if (tab != std::string_view::npos) v = v.substr(0, tab);
    while (!v.empty() && v.back() == ' ') v.remove_suffix(1);
    if (v.rfind("a/", 0) == 0 || v.rfind("b/", 0) == 0) v.remove_prefix(2);
    return std::string(v);
}

inline bool is_lang(std::string_view lang) {
    std::string l(lang);
    for (char& c : l)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return l == "diff" || l == "patch";
}

inline bool looks_like(std::string_view body) {
    bool sawOld = false, sawNew = false, sawHunk = false;
    std::size_t at = 0;
    while (at <= body.size()) {
        const std::size_t nl = body.find('\n', at);
        const std::string_view line = body.substr(at, (nl == std::string_view::npos ? body.size() : nl) - at);
        if (line.rfind("--- ", 0) == 0) sawOld = true;
        else if (line.rfind("+++ ", 0) == 0) sawNew = true;
        else if (line.rfind("@@", 0) == 0) sawHunk = true;
        // The answer can't change once the markers are in, and a
        // generated patch shouldn't be scanned whole to learn it again
        // on every frame that draws its window.
        if (sawHunk && (sawOld || sawNew)) return true;
        if (nl == std::string_view::npos) break;
        at = nl + 1;
    }
    return sawHunk && (sawOld || sawNew);
}

inline Parse parse(std::string_view body) {
    Parse out;
    if (!looks_like(body)) return out;
    File* cur = nullptr;
    bool inHunk = false;
    int oldNo = 0, newNo = 0;
    std::size_t at = 0;
    while (at <= body.size()) {
        const std::size_t nl = body.find('\n', at);
        const std::string_view line = body.substr(at, (nl == std::string_view::npos ? body.size() : nl) - at);
        if (line.rfind("--- ", 0) == 0) {
            out.files.push_back(File{});
            cur = &out.files.back();
            cur->old_path = strip_path_prefix(line.substr(4));
            inHunk = false;
            out.lines.push_back({Kind::Header, std::string(line)});
        } else if (line.rfind("+++ ", 0) == 0) {
            if (cur == nullptr) {
                out.files.push_back(File{});
                cur = &out.files.back();
            }
            cur->new_path = strip_path_prefix(line.substr(4));
            out.lines.push_back({Kind::Header, std::string(line)});
        } else if (line.rfind("@@", 0) == 0) {
            inHunk = true;
            const auto starts = hunk_starts(line);
            oldNo = starts.first;
            newNo = starts.second;
            out.lines.push_back({Kind::Hunk, std::string(line)});
        } else if (inHunk && !line.empty() && line[0] == '+') {
            out.lines.push_back({Kind::Added, std::string(line), 0, newNo ? newNo++ : 0});
            ++out.additions;
            if (cur) ++cur->additions;
        } else if (inHunk && !line.empty() && line[0] == '-') {
            out.lines.push_back({Kind::Removed, std::string(line), oldNo ? oldNo++ : 0, 0});
            ++out.deletions;
            if (cur) ++cur->deletions;
        } else if (inHunk && (line.empty() || line[0] == ' ' || line[0] == '\\')) {
            if (!line.empty() && line[0] == '\\')
                out.lines.push_back({Kind::Context, std::string(line)});
            else
                out.lines.push_back({Kind::Context, std::string(line),
                                     oldNo ? oldNo++ : 0, newNo ? newNo++ : 0});
        } else {
            inHunk = false;
            out.lines.push_back({Kind::Marker, std::string(line)});
        }
        if (nl == std::string_view::npos) break;
        at = nl + 1;
    }
    while (!out.lines.empty() && out.lines.back().kind == Kind::Context && out.lines.back().text.empty())
        out.lines.pop_back();
    out.ok = !out.lines.empty();
    return out;
}

inline std::string counts(int additions, int deletions) {
    return "+" + std::to_string(additions) + " \xe2\x88\x92" + std::to_string(deletions);
}

}
