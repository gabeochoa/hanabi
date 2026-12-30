#pragma once

// One ranked list behind the slash menu: built-ins, templates, workspace
// commands and skills together, because a person typing "/re" doesn't
// know which shelf the thing they mean is on.
//
// Shadowing is settled before ranking -- built-ins shadow everything that
// shares their spelling and templates shadow workspace commands -- so a
// spelling appears once, meaning the most local thing it can mean. A skill
// in the slash menu spells itself `skill:name`, which is what keeps it
// reachable beside a built-in or template of the same name. Unavailable rows sort
// last with their reason where the summary would be. Typing /draft
// exactly is the one sectioned output, since that verb's whole answer is
// a section of its own.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::slash_rank {

enum class Kind { Builtin, Template, WorkspaceCommand, Skill, SavedDrafts };

struct Row {
    Kind kind = Kind::Skill;
    std::string name;
    std::string hint;
    std::string detail;
    std::string badge;       // Built-in / Unavailable / Template / Sensitive...
    std::string unavailable; // the reason, when it can't run here
    int index = -1;          // into the caller's own list for this kind
    double usage = 0.0;
    int order = 0;
    // What choosing the row invokes, when that isn't the spelling shown:
    // `skill:code-review` invokes `code-review`.
    std::string value = "";
};

inline std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}
inline std::string squashed(std::string_view s) {
    std::string out;
    for (char c : lowered(s))
        if (c != '-' && c != '_' && c != ' ' && c != '/' && c != ':') out.push_back(c);
    return out;
}

// Exact, prefix, word prefix, then separator-insensitive contains.
// Anything else isn't a match, however much usage it has.
inline int match_class(std::string_view name, std::string_view query) {
    if (query.empty()) return 1;
    const std::string n = lowered(name);
    const std::string q = lowered(query);
    if (n == q) return 0;
    if (n.rfind(q, 0) == 0) return 1;
    for (std::size_t i = 0; i + 1 < n.size(); ++i)
        if ((n[i] == '-' || n[i] == '_' || n[i] == ' ' || n[i] == ':') &&
            n.compare(i + 1, q.size(), q) == 0)
            return 2;
    if (squashed(n).find(squashed(q)) != std::string::npos) return 3;
    return -1;
}

inline double prior(Kind k) {
    switch (k) {
        case Kind::Builtin: return 4.0;
        case Kind::Template: return 3.0;
        case Kind::WorkspaceCommand: return 2.0;
        case Kind::Skill: return 1.0;
        case Kind::SavedDrafts: return 0.0;
    }
    return 0.0;
}

// Usage that halves every ten days, so a skill somebody lived in last
// quarter doesn't outrank the one they used this morning.
inline double decayed(double score, std::int64_t updated_unix, std::int64_t now_unix) {
    if (updated_unix <= 0 || now_unix <= updated_unix) return score;
    const double days = static_cast<double>(now_unix - updated_unix) / 86400.0;
    return score * std::pow(0.5, days / 10.0);
}

inline std::vector<Row> rank(std::vector<Row> rows, std::string_view query) {
    std::vector<Row> out;
    std::vector<std::string> claimed;
    const auto claim = [&](const Row& r) {
        const std::string n = lowered(r.name);
        if (std::find(claimed.begin(), claimed.end(), n) != claimed.end()) return false;
        claimed.push_back(n);
        return true;
    };
    // Built-ins, then templates, then the rest: shadowing by shelf.
    for (Kind k : {Kind::Builtin, Kind::Template, Kind::WorkspaceCommand, Kind::Skill,
                   Kind::SavedDrafts})
        for (auto& r : rows)
            if (r.kind == k && match_class(r.name, query) >= 0 && claim(r))
                out.push_back(r);
    std::stable_sort(out.begin(), out.end(), [&](const Row& a, const Row& b) {
        if (a.unavailable.empty() != b.unavailable.empty()) return a.unavailable.empty();
        const int ca = match_class(a.name, query);
        const int cb = match_class(b.name, query);
        if (ca != cb) return ca < cb;
        const double sa = prior(a.kind) + a.usage;
        const double sb = prior(b.kind) + b.usage;
        if (sa != sb) return sa > sb;
        return a.order < b.order;
    });
    return out;
}

inline const char* heading(Kind k) {
    switch (k) {
        case Kind::Builtin: return "BUILT-IN";
        case Kind::Template: return "TEMPLATES";
        case Kind::WorkspaceCommand: return "WORKSPACE COMMANDS";
        case Kind::Skill: return "SKILLS";
        case Kind::SavedDrafts: return "SAVED DRAFTS";
    }
    return "";
}

}  // namespace hanabi::slash_rank
