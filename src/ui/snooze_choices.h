#pragma once

// The snooze presets the reader defined, and what they offer right now.
//
// A preset is a name and a rule in the same words the custom snooze prompt
// already takes -- "in 2h", "today 5pm", "monday 9am" -- because a second
// little language for the same times would only be a second one to get
// wrong. The rule is read again every time a menu opens, so a day-and-time
// preset means that day and time whenever it is picked, including across
// daylight saving.
//
// Pure: Settings keeps the list, the editor draws it, the menus offer it,
// and none of them decides what a preset may be.

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "snooze_parse.h"

namespace hanabi::snooze_choices {

struct Preset {
    std::string name;
    std::string when;  // a snooze_parse rule, as the reader typed it
    bool operator==(const Preset&) const = default;
};

inline constexpr std::size_t kMaxPresets = 8;
inline constexpr std::size_t kNameMax = 32;

// The presets Hanabi shipped with, said in the reader's own grammar. Order
// matters only where two rules land on the same instant: the earlier one
// keeps the row, which is how a duration used to win over the wall clock
// it collided with, and how tomorrow keeps a Monday that is also the next
// workday.
inline std::vector<Preset> defaults() {
    return {
        {"In 1 Hour", "in 1h"},
        {"In 3 Hours", "in 3h"},
        {"This Evening", "today 5pm"},
        {"Tomorrow Morning", "tomorrow 8am"},
        {"Next Workday", "next workday 8am"},
        {"In 1 Week", "in 7d"},
    };
}

inline std::string trimmed(std::string_view text) {
    const std::size_t b = text.find_first_not_of(" \t");
    if (b == std::string_view::npos) return {};
    return std::string(text.substr(b, text.find_last_not_of(" \t") - b + 1));
}

// Why this preset cannot be saved, or "" when it can. `replacing` is the
// name of the preset being edited, so keeping its own name is not a clash
// with itself.
inline std::string refusal(std::string_view raw_name, std::string_view raw_when,
                           const std::vector<Preset>& existing,
                           std::string_view replacing = {}) {
    const std::string name = trimmed(raw_name);
    const std::string when = trimmed(raw_when);
    if (name.empty()) return "Give the preset a name.";
    if (name.size() > kNameMax)
        return "A preset name is at most " + std::to_string(kNameMax) +
               " characters.";
    for (const Preset& p : existing)
        if (p.name == name && p.name != replacing)
            return "A preset called " + name + " already exists.";
    if (!snooze_parse::is_rule(when))
        return "Try `in 2h`, `today 5pm`, `monday 9am` or `next workday`.";
    if (replacing.empty() && existing.size() >= kMaxPresets)
        return "That is " + std::to_string(kMaxPresets) +
               " presets; remove one to add another.";
    return {};
}

// The list after a save the refusal above allowed. An edit keeps the
// preset's place, because the place is what breaks ties in the menu.
inline std::vector<Preset> saved(std::vector<Preset> existing,
                                 std::string_view raw_name,
                                 std::string_view raw_when,
                                 std::string_view replacing = {}) {
    Preset next{trimmed(raw_name), trimmed(raw_when)};
    for (Preset& p : existing)
        if (!replacing.empty() && p.name == replacing) {
            p = next;
            return existing;
        }
    existing.push_back(std::move(next));
    return existing;
}

struct Offer {
    Preset preset;
    std::int64_t until = 0;
    bool operator==(const Offer&) const = default;
};

// What a menu can offer at this moment, soonest first. A rule whose time
// has gone -- this evening, after five -- offers nothing rather than
// quietly meaning tomorrow, and two rules on one instant make one row.
inline std::vector<Offer> offers(
    const std::vector<Preset>& presets, std::int64_t now,
    const snooze_presets::LocalCalendar& cal = {}) {
    std::vector<Offer> out;
    for (const Preset& p : presets) {
        const auto read = snooze_parse::parse(p.when, now, cal);
        if (read.kind != snooze_parse::Command::Kind::Set) continue;
        if (std::any_of(out.begin(), out.end(),
                        [&](const Offer& o) { return o.until == read.until; }))
            continue;
        out.push_back({p, read.until});
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const Offer& a, const Offer& b) {
                         return a.until < b.until;
                     });
    return out;
}

inline std::string offer_text(const Offer& offer, std::int64_t now,
                              const snooze_presets::LocalCalendar& cal = {}) {
    return offer.preset.name + " \xe2\x80\x94 " +
           snooze_presets::due_text(offer.until, now, cal);
}

// A stable debug name for a preset's menu row, from the name the reader
// chose. Nothing here has to survive a rename -- it names a row on screen,
// not a record.
inline std::string slug(std::string_view name) {
    std::string out;
    for (const char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)))
            out.push_back(
                static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        else if (!out.empty() && out.back() != '_')
            out.push_back('_');
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out.empty() ? std::string("preset") : out;
}

}  // namespace hanabi::snooze_choices
