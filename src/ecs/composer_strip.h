#pragma once
// ---------------------------------------------------------------------------
// The composer's control strip: what each chip SAYS, by pane width.
//
// The reference client, 0.7.1 (the user-supplied screenshot of 2026-09-12), draws the strip as a row
// of glyph+count chips whose words leave as the pane narrows -- StripFit.swift
// and its rungs, ChildRow.label, NodeAttachment.chipLabel, SkillUse.chipLabel,
// PlanChipText.label. The thresholds and the wording here are theirs. The
// reference's two panes are ~690 wide, the counts-only rung, which is why it
// reads "137", "2", "1 running" and "0 of 4".
//
// Pure: no UI, no graphics, so tests/unit/test_composer_strip.cpp can hold
// every rule to the source.
// ---------------------------------------------------------------------------
#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "../api/types.h"

namespace ecs::model {

// The rung a width buys is the best whose threshold it meets (StripFit.swift:
// full 902, chipGlyphs 777, countsOnly 533, bareCounts 490, plainModel 414);
// each flag below is "the rung is BETTER than the one that sheds it", so the
// unit survives down to 777, the state word to 533, the model's detail to 490.
struct StripFit {
    bool counts_keep_unit;        // "2 nodes" rather than "2"        (>= 777)
    bool counts_keep_state_word;  // "1 running" rather than "1"      (>= 533)
    bool model_keeps_detail;      // "(High)" beside the model         (>= 490)
};

inline StripFit strip_fit(float paneW) {
    return StripFit{paneW >= 777.0f, paneW >= 533.0f, paneW >= 490.0f};
}

// ChildRow.label: the running count with its state word while any child
// runs, the total otherwise; singular on both branches.
inline std::string sub_agents_chip_label(int total, int running,
                                         const StripFit& fit) {
    if (running > 0) {
        if (!fit.counts_keep_unit)
            return fit.counts_keep_state_word
                       ? std::to_string(running) + " running"
                       : std::to_string(running);
        return running == 1 ? "1 sub-agent running"
                            : std::to_string(running) + " sub-agents running";
    }
    if (!fit.counts_keep_unit) return std::to_string(total);
    return total == 1 ? "1 sub-agent" : std::to_string(total) + " sub-agents";
}

// NodeAttachment.chipLabel.
inline std::string nodes_chip_label(std::size_t n, const StripFit& fit) {
    if (!fit.counts_keep_unit) return std::to_string(n);
    return n == 1 ? "1 node" : std::to_string(n) + " nodes";
}

// SkillUse.chipLabel over the distinct skills this transcript loaded.
inline std::string skills_chip_label(std::size_t distinct, const StripFit& fit) {
    if (!fit.counts_keep_unit) return std::to_string(distinct);
    return distinct == 1 ? "1 skill" : std::to_string(distinct) + " skills";
}

// Distinct skills loaded into a transcript: its Skill events, counted by
// text (the skill's name), the way the reference counts `invokedSkills`.
inline std::size_t distinct_skills_loaded(const api::Session& s) {
    std::vector<std::string_view> seen;
    for (const api::Message& m : s.messages) {
        if (m.kind != api::EventKind::Skill) continue;
        const std::string_view name = m.text;
        if (std::find(seen.begin(), seen.end(), name) == seen.end())
            seen.push_back(name);
    }
    return seen.size();
}

// What the strip can actually hold, measured rather than guessed from a
// breakpoint.
//
// The rungs above shed WORDS by pane width, which is the reference's rule
// for the reference's strip. Hanabi's strip carries more than that strip
// does -- an attach button, a tool-fold chip, a status caption, a files
// chip, Send itself -- and several of those are as long as a server or a
// model name likes, so no pane width promises they fit. Measured in the
// crash report this came from: a 155pt right cluster starting at 502 in a
// 537.5pt row, in a pane just past the 560 "compact" line, because every
// individual rule had said yes and nobody had added them up.
//
// So the row is a budget. The right cluster claims first, Send before
// anything, because a composer whose Send has left the pane is not a
// composer. The tail chips are reserved next, there being no other way
// to reach a plan. What's left goes to the counts, the model, the context
// reading and the caption, and the caption -- the one item that is
// prose -- is the one that ellipsises rather than the one that pushes.
struct StripBudget {
    float room = 0.0f;   // points available to this cluster
    float used = 0.0f;

    [[nodiscard]] float left() const { return room - used; }
    // Take `width` whether it fits or not. Send is the only caller: in a
    // pane too narrow even for Send, optional controls must not inherit
    // the room its failed claim would otherwise leave behind.
    void claim_required(float width) { used += std::max(0.0f, width); }
    // Take `width` if it fits beside `reserve`, and say whether it did.
    bool claim(float width, float reserve = 0.0f) {
        if (width <= 0.0f || used + width + reserve > room + 0.5f) return false;
        used += width;
        return true;
    }
    // Take as much of `width` as fits beside `reserve`, down to `floor`.
    // Zero when even the floor doesn't fit, which is the caller shedding
    // the item rather than drawing a sliver of it.
    float claim_flexible(float width, float floor, float reserve = 0.0f) {
        const float granted = std::min(width, left() - reserve);
        if (granted < floor) return 0.0f;
        used += granted;
        return granted;
    }
};

// One strip chip's whole cost: its box (4 pad, a 12 glyph, 4 of gap, the
// words, 4 pad) and the 10 of margin after it. The renderer sizes the box
// from the same numbers, in strip_chip_cfg.
inline constexpr float kStripChipChrome = 24.0f;
inline constexpr float kStripChipMargin = 10.0f;
[[nodiscard]] inline float strip_chip_cost(float textPx) {
    return kStripChipChrome + textPx + kStripChipMargin;
}

}  // namespace ecs::model
