#pragma once

// A theme the reader assigns to a machine, kept on this Mac.
//
// The assignment sits between the app theme and a thread's own. Opening
// work that runs on the studio Mac should look like the studio Mac looks
// here, without a trip through every thread's menu, and a thread the
// reader has already dressed by hand shouldn't lose that to whichever
// machine it picked up. Mode and palette move together, because a
// thread that asked for a dark palette and a machine wearing a light one
// can't each have half of the decision; the accent stands apart, so a
// thread that only chose an accent keeps it over its machine's palette.
//
// A thread can hold several machines. The first attached one with an
// assignment supplies the look, which keeps the answer stable when an
// unthemed helper joins and leaves the order the backend reported as the
// only tie-break we have. Nothing here travels: a machine publishing its
// own theme to every client is a server fact, and this client doesn't
// pretend a local table is that fact.

#include "session_theme.h"

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::machine_theme {

struct Assignment {
    std::string machine;
    session_theme::Choice choice;
};

// How a pane says which machine is in play. A pill names it, a swatch
// wears the assigned palette's own colours and says nothing, and off
// leaves the theme itself to do the work.
enum class Mark { Pill, Swatch, Off };

inline Mark mark_from_key(std::string_view key) {
    if (key == "swatch") return Mark::Swatch;
    if (key == "off") return Mark::Off;
    return Mark::Pill;
}
inline const char* mark_key(Mark mark) {
    return mark == Mark::Swatch ? "swatch" : mark == Mark::Off ? "off" : "pill";
}

// A stored assignment this build can honour, in its canonical spelling.
// Settings can outlive a preset, and a hand-edited file can name anything,
// so an unknown palette or accent is dropped on the way in rather than
// handed to the theme scope to shrug at every frame. Accents aren't
// offered for machines -- the picker chooses a palette -- but a stored
// choice that carries a known one keeps it.
inline std::string sanitized(std::string_view stored) {
    // Every part has to be one this build knows. Dropping just the
    // unknown palette from "gone-forever+dark" would quietly reassign
    // that box to Night, which is a different choice than anybody made.
    std::size_t at = 0;
    while (at <= stored.size() && !stored.empty()) {
        const std::size_t plus = stored.find('+', at);
        const std::string_view part =
            stored.substr(at, plus == std::string_view::npos ? plus : plus - at);
        if (!part.empty() && part != "inherit" && !session_theme::is_mode(part) &&
            !session_theme::is_palette(part) && part != "violet" &&
            part != "green" && part != "amber")
            return "";
        if (plus == std::string_view::npos) break;
        at = plus + 1;
    }
    session_theme::Choice c = session_theme::parse(stored);
    if (!c.palette.empty())
        c.mode = session_theme::palette_is_dark(c.palette) ? "dark" : "light";
    // An accent on its own isn't a machine theme. It would tint work
    // without identifying it, and the picker never writes one.
    if (c.mode.empty() && c.palette.empty()) return "";
    return session_theme::serialize(c);
}

inline std::optional<Assignment> assignment_for(
    const std::vector<std::string>& machines,
    const std::map<std::string, std::string>& assigned) {
    for (const std::string& machine : machines) {
        const auto it = assigned.find(machine);
        if (it == assigned.end()) continue;
        const session_theme::Choice choice = session_theme::parse(it->second);
        if (!choice.inherits()) return Assignment{machine, choice};
    }
    return std::nullopt;
}

// The machine a pane's marker names: the one supplying the theme where
// there is one, otherwise the first attached, since knowing where work
// runs is worth saying even before anybody themes the box.
inline std::string marked_machine(
    const std::vector<std::string>& machines,
    const std::map<std::string, std::string>& assigned) {
    if (const auto a = assignment_for(machines, assigned)) return a->machine;
    for (const std::string& m : machines)
        if (!m.empty()) return m;
    return "";
}

inline session_theme::Choice effective(session_theme::Choice thread,
                                       const std::optional<Assignment>& machine) {
    if (!machine) return thread;
    session_theme::Choice out = machine->choice;
    if (!thread.mode.empty() || !thread.palette.empty()) {
        out.mode = thread.mode;
        out.palette = thread.palette;
        // A bare palette from an older file still names its own side.
        if (out.mode.empty() && !out.palette.empty())
            out.mode = session_theme::palette_is_dark(out.palette) ? "dark"
                                                                    : "light";
    }
    if (!thread.accent.empty()) out.accent = thread.accent;
    return out;
}

// The palette key a choice paints with, for a swatch that has to wear a
// machine's colours while another palette is up. Empty when the choice
// names none.
inline std::string palette_key(const session_theme::Choice& c) {
    if (!c.palette.empty()) return c.palette;
    return c.mode;
}

inline std::string label_for(std::string_view stored) {
    const session_theme::Choice c = session_theme::parse(stored);
    const std::string key = palette_key(c);
    if (key.empty()) return "App theme";
    const auto* p = theme_presets::find(key);
    return p != nullptr ? p->label : "App theme";
}

// Every machine worth offering in Settings, in a stable order: the ones
// announcing themselves, the ones threads are attached to, and the ones
// already themed, because a box that's off today still owns its row and
// its assignment shouldn't become unreachable.
inline std::vector<std::string> known(
    const std::vector<std::string>& seen,
    const std::map<std::string, std::string>& assigned) {
    std::vector<std::string> out;
    const auto add = [&](const std::string& m) {
        if (m.empty()) return;
        for (const std::string& have : out)
            if (have == m) return;
        out.push_back(m);
    };
    for (const std::string& m : seen) add(m);
    for (const auto& [m, choice] : assigned) {
        (void)choice;
        add(m);
    }
    std::sort(out.begin(), out.end());
    return out;
}

}  // namespace hanabi::machine_theme
