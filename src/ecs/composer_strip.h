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
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "../api/types.h"

namespace ecs::model {

// The reference's rungs stay, but its width thresholds don't: those were
// calibration readings for its chips, and settle_strip below measures
// ours. Each flag is "the rung is better than the one that sheds it".
struct StripFit {
    bool counts_keep_unit;        // "2 nodes" rather than "2"
    bool counts_keep_state_word;  // "1 running" rather than "1"
    bool model_keeps_detail;      // "(High)" beside the model
};

// The December ladder, measured rather than copied, with one deliberate
// departure from the reference: the bottom row doesn't stack. The
// reference's thresholds are calibration readings its budget adjusts by
// the chips it actually draws, so this settle step prices hanabi's own
// drawn chips and actions. Hidden items simply aren't in the vectors.
// Notices aren't priced here either -- they stand on the dock shelf above
// the field, the way the reference keeps them, so a long sentence can't
// shed chip words or grow the toolbar.
//
// The ladder spends what's recoverable first. A stale marker and the
// disclosure words go before a count loses its noun, the token figure
// goes while its bar still says the same thing, and the model keeps its
// name until nothing cheaper is left. Below the squeezed rung the row
// still doesn't wrap: chips leave in the order below, facts before
// controls, until the actions and what's left fit the pane it's handed.
// That's what a 116pt pane gets -- paperclip, cancel and Send inside it,
// rather than three rows of chips it can't read anyway.
enum class StripRung : int {
    Full = 0,
    ChipGlyphs,  // no stale marker; the layers control is a glyph at every rung
    CountsOnly,
    BareCounts,  // the context bar stands alone
    PlainModel,
    ShortModel,
    Squeezed,  // the model is a glyph too
};
inline constexpr int kStripRungs = 7;
inline constexpr float kStripHysteresis = 16.0f;
inline constexpr float kStripGutter = 14.0f;

inline StripFit strip_fit_for_rung(int rung) {
    return StripFit{rung <= static_cast<int>(StripRung::ChipGlyphs),
                    rung <= static_cast<int>(StripRung::CountsOnly),
                    rung <= static_cast<int>(StripRung::BareCounts)};
}

// Which chip a slot is, so the settle step can name what it dropped and
// the drawing can ask rather than recounting.
enum class StripChip : int {
    Subagents = 0,
    Nodes,
    Model,
    Layers,
    ContextBar,
    ContextLabel,
    AddSelection,
    Selected,
    Skills,
    Sensitive,
    Changes,
    Plan,
    Folder,
    Options,
    Other,
};

// One drawn chip's slot at each rung, margins included, richest first.
struct StripItem {
    StripChip chip = StripChip::Other;
    std::array<float, kStripRungs> widths{};
};

struct StripPlan {
    int rung = 0;
    float room = 0.0f;
    float gutter = kStripGutter;
    float chips_w = 0.0f;    // what's still drawn, at the chosen rung
    float actions_w = 0.0f;  // the right-hand reserve
    std::uint32_t dropped = 0;
    [[nodiscard]] bool draws(StripChip chip) const {
        return (dropped & (1u << static_cast<int>(chip))) == 0;
    }
    // The whole promise, in one place the test can hold: drawn chips, the
    // gap between the clusters, and the actions fit the room.
    [[nodiscard]] bool fits() const {
        return chips_w + (chips_w > 0.0f && actions_w > 0.0f ? 6.0f : 0.0f) +
                   actions_w <=
               room + 0.01f;
    }
};

inline StripPlan settle_strip(float paneW,
                              const std::vector<StripItem>& chips,
                              const std::vector<float>& actions,
                              int previous_rung = -1) {
    StripPlan plan;
    float actions_w = 0.0f;
    for (std::size_t i = 0; i < actions.size(); ++i)
        actions_w += actions[i] + (i > 0 ? 6.0f : 0.0f);
    plan.actions_w = actions_w;
    // The 14 inset is the design, so it only gives where the actions
    // alone wouldn't fit inside it. Send leaving the pane is worse than
    // a narrow pane losing its margin.
    plan.gutter = std::clamp((paneW - actions_w) * 0.5f, 0.0f, kStripGutter);
    plan.room = std::max(0.0f, paneW - plan.gutter * 2.0f);
    const auto chips_at = [&](int rung, std::uint32_t dropped) {
        float total = 0.0f;
        for (const StripItem& item : chips)
            if ((dropped & (1u << static_cast<int>(item.chip))) == 0)
                total += item.widths[static_cast<std::size_t>(rung)];
        return total;
    };
    const auto one_row = [&](int rung, std::uint32_t dropped = 0) {
        const float drawn = chips_at(rung, dropped);
        return drawn + actions_w +
               (drawn > 0.0f && !actions.empty() ? 6.0f : 0.0f);
    };
    int best = -1;
    for (int rung = 0; rung < kStripRungs; ++rung) {
        if (one_row(rung) <= plan.room) {
            best = rung;
            break;
        }
    }
    if (best >= 0) {
        // Hysteresis only resists upgrading on a drag: a previous rung
        // that still fits stands until a richer one fits with room spare.
        // It never keeps a rung that no longer fits.
        if (previous_rung > best && previous_rung < kStripRungs &&
            one_row(previous_rung) <= plan.room &&
            one_row(best) + kStripHysteresis > plan.room)
            best = previous_rung;
        plan.rung = best;
        plan.chips_w = chips_at(best, 0);
        return plan;
    }
    plan.rung = static_cast<int>(StripRung::Squeezed);
    // Facts before controls, and the plan near the end: it's the chip a
    // narrow pane is most likely to be open for. The context bar goes
    // before the counts around it because it's the widest squeezed slot
    // and its popover isn't the only way to learn the number.
    constexpr StripChip kDropOrder[] = {
        StripChip::Selected,   StripChip::ContextLabel,
        StripChip::Skills,     StripChip::Subagents,
        StripChip::ContextBar, StripChip::Changes,
        StripChip::Other,      StripChip::Options,
        StripChip::Folder,     StripChip::Nodes,
        StripChip::Plan,       StripChip::AddSelection,
        StripChip::Sensitive,  StripChip::Model,
        StripChip::Layers,
    };
    for (const StripChip chip : kDropOrder) {
        if (one_row(plan.rung, plan.dropped) <= plan.room) break;
        plan.dropped |= 1u << static_cast<int>(chip);
    }
    plan.chips_w = chips_at(plan.rung, plan.dropped);
    return plan;
}

// A vendor prefix the name can spare, and only where what remains still
// reads as a name. "Claude Opus 5" becomes "Opus 5"; a version number
// standing alone wouldn't, so "GPT-5.5" stays whole.
inline std::string short_model_name(const std::string& name) {
    for (const std::string_view prefix :
         {"Claude ", "GPT-", "Gemini ", "Llama ", "Aurora "}) {
        if (!name.starts_with(prefix)) continue;
        const std::string rest = name.substr(prefix.size());
        if (!rest.empty() &&
            ((rest[0] >= 'A' && rest[0] <= 'Z') ||
             (rest[0] >= 'a' && rest[0] <= 'z')))
            return rest;
    }
    return name;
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
    if (n == 0) return fit.counts_keep_unit ? "Nodes\xe2\x80\xa6" : "";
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

}  // namespace ecs::model
