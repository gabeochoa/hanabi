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

// The December ladder, measured rather than copied. The reference's
// thresholds are calibration readings its budget adjusts by the chips it
// actually draws, so this settle step prices hanabi's own drawn chips and
// actions: hidden items simply aren't in the vectors, toggles shed their
// words before anything leaves, and stacking takes two facts -- the
// squeezed rung, and that row still being wider than the room. Below the
// widths the reference can reach, the strip and then the actions wrap,
// which keeps every control inside whatever pane it's handed.
enum class StripRung : int {
    Full = 0,
    ChipGlyphs,
    CountsOnly,
    BareCounts,
    PlainModel,
    ShortModel,
    Squeezed,
};
inline constexpr int kStripRungs = 7;
inline constexpr float kStripHysteresis = 16.0f;
inline constexpr float kStripRowH = 24.0f;
inline constexpr float kStripRowGap = 6.0f;
// A caption on one line needs at least this much to say anything; under it,
// the dock stacks and gives the caption a row of its own.
inline constexpr float kStripCaptionMin = 48.0f;

inline StripFit strip_fit_for_rung(int rung) {
    return StripFit{rung <= static_cast<int>(StripRung::ChipGlyphs),
                    rung <= static_cast<int>(StripRung::CountsOnly),
                    rung <= static_cast<int>(StripRung::BareCounts)};
}

// One drawn chip's slot at each rung, margins included, richest first.
struct StripItem {
    std::array<float, kStripRungs> widths{};
};

struct StripPlan {
    int rung = 0;
    bool stacked = false;
    int chip_rows = 1;
    int action_rows = 1;
    bool caption_row = false;
    float room = 0.0f;
    float chips_w = 0.0f;    // one-row total at the chosen rung
    float actions_w = 0.0f;  // one-row reserve
    float extra_h = 0.0f;    // over the resting toolbar band
};

inline int strip_pack_rows(const std::vector<float>& slots, float room,
                           float gap) {
    if (slots.empty()) return 0;
    int rows = 1;
    float used = 0.0f;
    for (const float slot : slots) {
        const float need = used > 0.0f ? gap + slot : slot;
        if (used > 0.0f && used + need > room) {
            ++rows;
            used = slot;
        } else {
            used += need;
        }
    }
    return rows;
}

inline StripPlan settle_strip(float paneW,
                              const std::vector<StripItem>& chips,
                              const std::vector<float>& actions,
                              float caption_min, int previous_rung = -1) {
    StripPlan plan;
    plan.room = std::max(0.0f, paneW - 28.0f);
    float actions_w = 0.0f;
    for (std::size_t i = 0; i < actions.size(); ++i)
        actions_w += actions[i] + (i > 0 ? 6.0f : 0.0f);
    plan.actions_w = actions_w;
    const auto chips_at = [&](int rung) {
        float total = 0.0f;
        for (const StripItem& item : chips)
            total += item.widths[static_cast<std::size_t>(rung)];
        return total;
    };
    const auto one_row = [&](int rung) {
        float total = chips_at(rung) + actions_w;
        if (!chips.empty() && !actions.empty()) total += 6.0f;
        if (caption_min > 0.0f) total += caption_min + 10.0f;
        return total;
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
        plan.chips_w = chips_at(best);
        return plan;
    }
    plan.rung = static_cast<int>(StripRung::Squeezed);
    plan.stacked = true;
    plan.caption_row = caption_min > 0.0f;
    std::vector<float> slots;
    for (const StripItem& item : chips)
        slots.push_back(std::min(plan.room, item.widths.back()));
    plan.chips_w = chips_at(plan.rung);
    plan.chip_rows = strip_pack_rows(slots, plan.room, 0.0f);
    plan.action_rows = std::max(1, strip_pack_rows(actions, plan.room, 6.0f));
    float band = 6.0f + 8.0f;  // below the hairline, above the bottom
    int sections = 0;
    if (plan.chip_rows > 0) {
        band += static_cast<float>(plan.chip_rows) * kStripRowH +
                static_cast<float>(plan.chip_rows - 1) * kStripRowGap;
        ++sections;
    }
    if (plan.caption_row) {
        band += kStripRowH;
        ++sections;
    }
    band += static_cast<float>(plan.action_rows) * kStripRowH +
            static_cast<float>(plan.action_rows - 1) * kStripRowGap;
    ++sections;
    band += static_cast<float>(std::max(0, sections - 1)) * kStripRowGap;
    plan.extra_h = band - 38.0f;
    return plan;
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

}  // namespace ecs::model
