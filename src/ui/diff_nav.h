#pragma once

// Getting around a large change: the file tree, the context a hunk keeps
// folded until the reader asks for it, find across every loaded file, and
// the fingerprint that says whether a viewed file is still the file that
// was viewed.
//
// Pure, for the same reason diff_view.h is. A tree that drops a file, a
// fold that eats a changed line, or a viewed tick that survives a new edit
// all look plausible in a screenshot, so the decisions live here where a
// test can hold them exactly. The panel picks colours and column widths;
// what the reader can reach is decided here.
//
// Context expansion has an honest ceiling, and the model keeps it visible:
// it can only grow into lines already loaded -- the context an edit or a
// patch carried, or the whole file where the transcript knows it. Nothing
// here invents lines beyond them, and a gap always says how many loaded
// lines it holds.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "changed_files.h"
#include "unified_diff.h"

namespace hanabi::diff_nav {

using unified_diff::Kind;
using unified_diff::Line;

inline bool is_test(std::string_view path) {
    return changed_files::group_of(path) == changed_files::Group::Tests;
}

// ---------------------------------------------------------------- tree ----

struct TreeRow {
    bool directory = false;
    int depth = 0;
    std::string label;
    std::string dir;
    std::size_t file = 0;
    int files = 0;
};

namespace detail {

struct Node {
    std::string name;
    std::string path;
    std::map<std::string, std::unique_ptr<Node>> dirs;
    std::vector<std::pair<std::string, std::size_t>> files;
    int total = 0;
};

inline void emit(const Node& node, int depth, const std::set<std::string>& collapsed,
                 std::vector<TreeRow>& out) {
    for (const auto& [name, child] : node.dirs) {
        // A directory whose only content is one directory says nothing on
        // its own row, so the chain folds into one.
        const Node* at = child.get();
        std::string label = name;
        while (at->files.empty() && at->dirs.size() == 1) {
            const auto& only = *at->dirs.begin();
            label += "/" + only.first;
            at = only.second.get();
        }
        out.push_back(TreeRow{true, depth, label, at->path, 0, at->total});
        if (!collapsed.count(at->path)) emit(*at, depth + 1, collapsed, out);
    }
    std::vector<std::pair<std::string, std::size_t>> files = node.files;
    std::sort(files.begin(), files.end());
    for (const auto& [name, index] : files)
        out.push_back(TreeRow{false, depth, name, node.path, index, 0});
}

}  // namespace detail

// One row per directory the reader hasn't collapsed past, and per file
// under it. `paths` pairs each file's index with its path, so filtering
// before the tree never renumbers anything.
inline std::vector<TreeRow> tree(
    const std::vector<std::pair<std::size_t, std::string>>& paths,
    const std::set<std::string>& collapsed) {
    detail::Node root;
    for (const auto& [index, path] : paths) {
        detail::Node* at = &root;
        std::size_t from = 0;
        while (true) {
            ++at->total;
            const std::size_t slash = path.find('/', from);
            if (slash == std::string::npos) {
                at->files.emplace_back(path.substr(from), index);
                break;
            }
            const std::string name = path.substr(from, slash - from);
            auto& next = at->dirs[name];
            if (!next) {
                next = std::make_unique<detail::Node>();
                next->name = name;
                next->path = path.substr(0, slash);
            }
            at = next.get();
            from = slash + 1;
        }
    }
    std::vector<TreeRow> out;
    detail::emit(root, 0, collapsed, out);
    return out;
}

// ------------------------------------------------------- context folds ----

inline constexpr std::size_t kContextKeep = 3;
// Folding one or two lines behind a row that takes a line of its own saves
// nothing and costs a click, so a gap has to earn its row.
inline constexpr std::size_t kSmallestGap = 3;

struct Item {
    bool gap = false;
    Line line{Kind::Context, {}};
    std::size_t source = 0;
    int gap_id = 0;
    int hidden = 0;
    std::size_t first_hidden = 0;
    bool expanded = false;
};

inline std::vector<Item> fold_context(const std::vector<Line>& lines,
                                      const std::set<int>& expanded) {
    std::vector<Item> out;
    const auto is_change = [](Kind k) { return k == Kind::Added || k == Kind::Removed; };
    const bool any_change =
        std::any_of(lines.begin(), lines.end(), [&](const Line& l) { return is_change(l.kind); });
    const auto push = [&](std::size_t i) {
        Item it;
        it.line = lines[i];
        it.source = i;
        out.push_back(std::move(it));
    };
    if (!any_change) {
        for (std::size_t i = 0; i < lines.size(); ++i) push(i);
        return out;
    }
    std::size_t at = 0;
    while (at < lines.size()) {
        if (lines[at].kind != Kind::Context) {
            push(at++);
            continue;
        }
        std::size_t end = at;
        while (end < lines.size() && lines[end].kind == Kind::Context) ++end;
        const bool change_before = at > 0 && is_change(lines[at - 1].kind);
        const bool change_after = end < lines.size() && is_change(lines[end].kind);
        const std::size_t keep_head = change_before ? kContextKeep : 0;
        const std::size_t keep_tail = change_after ? kContextKeep : 0;
        const std::size_t run = end - at;
        if ((!change_before && !change_after) || run < keep_head + keep_tail + kSmallestGap) {
            for (std::size_t i = at; i < end; ++i) push(i);
            at = end;
            continue;
        }
        const std::size_t first_hidden = at + keep_head;
        const std::size_t past_hidden = end - keep_tail;
        const int id = static_cast<int>(at);
        const bool open = expanded.count(id) != 0;
        for (std::size_t i = at; i < first_hidden; ++i) push(i);
        Item gap;
        gap.gap = true;
        gap.source = first_hidden;
        gap.gap_id = id;
        gap.hidden = static_cast<int>(past_hidden - first_hidden);
        gap.first_hidden = first_hidden;
        gap.expanded = open;
        out.push_back(std::move(gap));
        if (open)
            for (std::size_t i = first_hidden; i < past_hidden; ++i) push(i);
        for (std::size_t i = past_hidden; i < end; ++i) push(i);
        at = end;
    }
    return out;
}

// The gap holding a source line, or -1. Find uses this to grow the context
// around a match instead of jumping to a line that isn't on screen.
inline int gap_holding(const std::vector<Line>& lines, std::size_t source) {
    for (const Item& it : fold_context(lines, {}))
        if (it.gap && source >= it.first_hidden &&
            source < it.first_hidden + static_cast<std::size_t>(it.hidden))
            return it.gap_id;
    return -1;
}

// ---------------------------------------------------------------- find ----

inline std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

struct Match {
    std::size_t file = 0;
    std::size_t line = 0;
    static constexpr std::size_t kPath = static_cast<std::size_t>(-1);
};

// Every loaded file, paths first within a file, then its lines in order.
// One match per line: the reader steps between places.
inline std::vector<Match> find(
    const std::vector<std::pair<std::size_t, std::string>>& paths,
    const std::vector<std::vector<Line>>& lines_by_file, std::string_view query) {
    std::vector<Match> out;
    if (query.empty()) return out;
    const std::string want = lowered(query);
    for (std::size_t k = 0; k < paths.size(); ++k) {
        if (lowered(paths[k].second).find(want) != std::string::npos)
            out.push_back(Match{paths[k].first, Match::kPath});
        if (k >= lines_by_file.size()) continue;
        for (std::size_t i = 0; i < lines_by_file[k].size(); ++i)
            if (lowered(lines_by_file[k][i].text).find(want) != std::string::npos)
                out.push_back(Match{paths[k].first, i});
    }
    return out;
}

// -------------------------------------------------------------- viewed ----

// What a viewed tick was earned against. The transcript can edit the same
// file again after the reader ticked it, and a tick that survives that
// says the new change was read when it wasn't.
inline std::string fingerprint(const std::vector<std::string>& parts) {
    std::uint64_t h = 1469598103934665603ull;
    const auto eat = [&](unsigned char c) {
        h ^= c;
        h *= 1099511628211ull;
    };
    for (const std::string& part : parts) {
        for (const char c : part) eat(static_cast<unsigned char>(c));
        eat(0);
        eat(255);
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    for (int i = 15; i >= 0; --i) out.push_back(kHex[(h >> (i * 4)) & 0xf]);
    return out;
}

}  // namespace hanabi::diff_nav
