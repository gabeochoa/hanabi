#pragma once

// The thread details popover's rows, in the order the reader arranged
// them, and the token values behind the usage rows.
//
// One list carries order and visibility together, because two lists can
// disagree about a row. On disk a shown row is its id and a hidden row
// is "-id"; normalising keeps the first spelling of every known row,
// drops ids this build doesn't know, and appends rows an old file
// never had, shown. That last part is what lets a row added later appear
// without a migration, and lets a file from a newer build lose only
// the rows this one can't draw.
//
// Usage is tokens, and only tokens. The ledger the server reports has
// no price in it, and this model adds no price table of its own: a
// count the server didn't send reads as no row at all, never as a
// zero, an estimate, or an amount of money.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../api/types.h"
#include "../util/format.h"

namespace hanabi::thread_details {

enum class Row {
    Status,
    Model,
    Harness,
    Nodes,
    Context,
    Lifetime,
    Cache,
    LastCall,
    LastCompaction,
    SubAgentTokens,
    SubAgents,
    Plan,
    ChangedFiles,
    Skills,
    LastActivity,
};

struct Definition {
    Row row;
    std::string_view id;     // what settings.json stores; never the label
    std::string_view label;
    bool usage = false;      // a row whose value is a token count
};

inline constexpr auto kRows = std::to_array<Definition>({
    {Row::Status, "status", "Status"},
    {Row::Model, "model", "Model"},
    {Row::Harness, "harness", "Harness"},
    {Row::Nodes, "nodes", "Nodes"},
    {Row::Context, "context", "Context", true},
    {Row::Lifetime, "lifetime_tokens", "Lifetime tokens", true},
    {Row::Cache, "cache", "Cache", true},
    {Row::LastCall, "last_call", "Last call", true},
    {Row::LastCompaction, "last_compaction", "Last compaction", true},
    {Row::SubAgentTokens, "sub_agent_tokens", "Sub-agent tokens", true},
    {Row::SubAgents, "sub_agents", "Sub-agents"},
    {Row::Plan, "plan", "Plan"},
    {Row::ChangedFiles, "changed_files", "Changed files"},
    {Row::Skills, "skills", "Skills"},
    {Row::LastActivity, "last_activity", "Last activity"},
});

inline constexpr const Definition& definition(Row row) {
    for (const Definition& d : kRows)
        if (d.row == row) return d;
    return kRows.front();
}

struct Choice {
    Row row;
    bool shown = true;
    bool operator==(const Choice&) const = default;
};

using Arrangement = std::vector<Choice>;

inline Arrangement defaults() {
    Arrangement out;
    out.reserve(kRows.size());
    for (const Definition& d : kRows) out.push_back({d.row, true});
    return out;
}

inline Arrangement normalize(const std::vector<std::string>& tokens) {
    Arrangement out;
    out.reserve(kRows.size());
    for (const std::string& token : tokens) {
        const bool hidden = token.starts_with('-');
        const std::string_view id =
            hidden ? std::string_view(token).substr(1) : std::string_view(token);
        for (const Definition& d : kRows) {
            if (d.id != id) continue;
            if (std::none_of(out.begin(), out.end(),
                             [&](const Choice& c) { return c.row == d.row; }))
                out.push_back({d.row, !hidden});
            break;
        }
    }
    for (const Definition& d : kRows)
        if (std::none_of(out.begin(), out.end(),
                         [&](const Choice& c) { return c.row == d.row; }))
            out.push_back({d.row, true});
    return out;
}

inline std::vector<std::string> encode(const Arrangement& arrangement) {
    std::vector<std::string> out;
    out.reserve(arrangement.size());
    for (const Choice& c : arrangement)
        out.push_back((c.shown ? std::string() : std::string("-")) +
                      std::string(definition(c.row).id));
    return out;
}

// A complete arrangement, whatever the caller handed over. The store
// runs every write through here, so a partial list from any surface
// can't drop a row out of the catalog.
inline Arrangement complete(const Arrangement& arrangement) {
    return normalize(encode(arrangement));
}

inline int index_of(const Arrangement& arrangement, Row row) {
    for (std::size_t i = 0; i < arrangement.size(); ++i)
        if (arrangement[i].row == row) return static_cast<int>(i);
    return -1;
}

inline Arrangement move(Arrangement arrangement, Row row, int to) {
    const int from = index_of(arrangement, row);
    if (from < 0 || arrangement.empty()) return arrangement;
    to = std::clamp(to, 0, static_cast<int>(arrangement.size()) - 1);
    if (to == from) return arrangement;
    const Choice taken = arrangement[static_cast<std::size_t>(from)];
    arrangement.erase(arrangement.begin() + from);
    arrangement.insert(arrangement.begin() + to, taken);
    return arrangement;
}

inline Arrangement step(const Arrangement& arrangement, Row row, int delta) {
    const int from = index_of(arrangement, row);
    return from < 0 ? arrangement : move(arrangement, row, from + delta);
}

inline Arrangement toggle(Arrangement arrangement, Row row) {
    for (Choice& c : arrangement)
        if (c.row == row) c.shown = !c.shown;
    return arrangement;
}

// Where a dragged row lands. The drag measures from where the press
// started rather than from row rects, so the answer doesn't depend on
// a layout that hasn't run yet, and it rounds rather than floors: a
// row swaps when the pointer passes its neighbour's middle, which is
// when the reader expects it to.
inline int drag_target(int from, float deltaY, float rowH, int count) {
    if (count <= 0 || rowH <= 0.0f) return from;
    const int steps = static_cast<int>(std::lround(deltaY / rowH));
    return std::clamp(from + steps, 0, count - 1);
}

inline Arrangement drag_preview(const Arrangement& original, Row row,
                                float deltaY, float rowH) {
    const int from = index_of(original, row);
    if (from < 0) return original;
    return move(original, row,
                drag_target(from, deltaY, rowH,
                            static_cast<int>(original.size())));
}

// --- The usage values ---------------------------------------------------
//
// `budget` is the compaction budget the context meter already uses:
// the server's own denominator when it sent one, the configured one
// otherwise, 0 for neither. An empty answer means the server didn't
// report this row for this thread, and the popover draws no row.

inline std::string usage_value(Row row, const api::ContextUsage& usage,
                               int64_t budget) {
    const auto n = [](int64_t v) {
        return fmtutil::compact_count(std::max<int64_t>(0, v));
    };
    const auto in_out = [&](int64_t in, int64_t out) {
        if (in < 0 && out < 0) return std::string();
        if (out < 0) return n(in) + " in";
        if (in < 0) return n(out) + " out";
        return n(in) + " in \xc2\xb7 " + n(out) + " out";
    };
    switch (row) {
        case Row::Context: {
            if (!usage.counted()) return {};
            std::string out = n(usage.used_tokens);
            if (budget > 0) {
                const int pct = static_cast<int>(std::lround(
                    100.0 * static_cast<double>(usage.used_tokens) /
                    static_cast<double>(budget)));
                out += " of " + n(budget) + " tokens \xc2\xb7 " +
                       std::to_string(pct) + "%";
            } else {
                out += " tokens";
            }
            if (usage.stale) out += " \xc2\xb7 stale";
            return out;
        }
        case Row::Lifetime:
            return in_out(usage.input_durable, usage.output_durable);
        case Row::Cache: {
            if (usage.cache_read_durable < 0 &&
                usage.cache_creation_durable < 0)
                return {};
            if (usage.cache_creation_durable < 0)
                return n(usage.cache_read_durable) + " read";
            if (usage.cache_read_durable < 0)
                return n(usage.cache_creation_durable) + " written";
            return n(usage.cache_read_durable) + " read \xc2\xb7 " +
                   n(usage.cache_creation_durable) + " written";
        }
        case Row::LastCall:
            return in_out(usage.last_call_input, usage.last_call_output);
        case Row::LastCompaction:
            if (usage.last_compaction_before < 0) return {};
            if (usage.last_compaction_after < 0)
                return "~" + n(usage.last_compaction_before) + " before";
            return "~" + n(usage.last_compaction_before) + " \xe2\x86\x92 ~" +
                   n(usage.last_compaction_after);
        case Row::SubAgentTokens:
            return in_out(usage.children_input, usage.children_output);
        default:
            return {};
    }
}

}  // namespace hanabi::thread_details
