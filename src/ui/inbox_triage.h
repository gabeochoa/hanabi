#pragma once

// Inbox triage: twelve commands, each off by itself and each remappable,
// sequences included. A master switch threw away the reason they ship off --
// a plain letter that does something nobody asked for -- so the switches are
// per command, and this file owns the table, the binding spelling, and what
// a recorder must refuse.
//
// Collisions are checked in one spelling. A menu chord arrives here already
// serialized the way shortcuts.h writes it ("cmd+shift+f"), a triage token
// uses the same words when it carries modifiers, and the comparison is then a
// string comparison rather than two tables hoping they agree.

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::triage {

enum class Command {
    Next,
    Previous,
    Open,
    Archive,
    Pin,
    Select,
    Search,
    Snooze,
    GoHome,
    GoPinned,
    GoArchived,
    GoSnoozed,
    Count
};

struct Definition {
    Command command;
    std::string_view key;
    std::string_view label;
    std::string_view detail;
    std::string_view shipped;
};

inline constexpr std::array<Definition, static_cast<std::size_t>(Command::Count)> kDefinitions{{
    {Command::Next, "next", "Next thread", "Moves the cursor down the thread list", "j"},
    {Command::Previous, "previous", "Previous thread", "Moves the cursor up the thread list", "k"},
    {Command::Open, "open", "Open thread", "Opens the thread under the cursor", "return"},
    {Command::Archive, "archive", "Archive thread",
     "Archives the checked selection, or the thread under the cursor", "e"},
    {Command::Pin, "pin", "Pin or unpin thread", "Pins or unpins the thread under the cursor", "s"},
    {Command::Select, "select", "Select thread",
     "Starts selecting and checks or unchecks the thread under the cursor", "x"},
    {Command::Search, "search", "Search threads", "Puts the keyboard in the sidebar search", "/"},
    {Command::Snooze, "snooze", "Snooze thread",
     "Snoozes the thread under the cursor until tomorrow morning", "b"},
    {Command::GoHome, "go_home", "Go to Home", "Shows the Home shelf", "g i"},
    {Command::GoPinned, "go_pinned", "Go to Pinned", "Shows the Pinned shelf", "g s"},
    {Command::GoArchived, "go_archived", "Go to Archived", "Shows the Archived shelf", "g e"},
    {Command::GoSnoozed, "go_snoozed", "Go to Snoozed", "Shows the Snoozed shelf", "g b"},
}};

// The nine an older install's master switch covered. Select, snooze and
// go-to-snoozed arrived with the per-command rows, so a reader who turned the
// old master on doesn't silently gain three new letters.
inline constexpr bool legacy(Command c) {
    return c != Command::Select && c != Command::Snooze && c != Command::GoSnoozed &&
           c != Command::Count;
}

inline const Definition& definition(Command c) {
    return kDefinitions[static_cast<std::size_t>(c)];
}

inline const Definition* find(std::string_view key) {
    for (const Definition& d : kDefinitions)
        if (d.key == key) return &d;
    return nullptr;
}

struct Binding {
    std::string first;
    std::string second;
    bool chorded() const { return !second.empty(); }
    bool empty() const { return first.empty(); }
    bool operator==(const Binding&) const = default;
};

inline Binding parse_binding(std::string_view spec) {
    Binding b;
    std::size_t i = 0;
    while (i < spec.size() && spec[i] == ' ') ++i;
    const std::size_t s1 = i;
    while (i < spec.size() && spec[i] != ' ') ++i;
    b.first = std::string(spec.substr(s1, i - s1));
    while (i < spec.size() && spec[i] == ' ') ++i;
    const std::size_t s2 = i;
    while (i < spec.size() && spec[i] != ' ') ++i;
    b.second = std::string(spec.substr(s2, i - s2));
    return b;
}

inline std::string serialize_binding(const Binding& b) {
    if (b.empty()) return {};
    return b.chorded() ? b.first + " " + b.second : b.first;
}

inline Binding shipped(Command c) { return parse_binding(definition(c).shipped); }

struct Resolved {
    Command command = Command::Count;
    bool pending_prefix = false;
    bool matched() const { return command != Command::Count; }
};

// Only switched-on commands take part, which the caller says by handing back
// an empty binding for the rest. A sequence's opening key waits and claims
// the next key whatever it is, so "g e" can never archive and a mistyped
// second key does nothing at all rather than falling through to a letter.
template <typename BindingOf>
Resolved resolve(std::string_view key, std::string_view pending, BindingOf binding_of) {
    Resolved out;
    if (!pending.empty()) {
        for (const Definition& d : kDefinitions) {
            const Binding b = binding_of(d.command);
            if (b.chorded() && b.first == pending && b.second == key) {
                out.command = d.command;
                return out;
            }
        }
        return out;
    }
    for (const Definition& d : kDefinitions) {
        const Binding b = binding_of(d.command);
        if (b.empty() || b.first != key) continue;
        if (b.chorded()) {
            out.pending_prefix = true;
            continue;
        }
        out.command = d.command;
        return out;
    }
    return out;
}

inline std::string display_token(std::string_view k) {
    if (k == "return") return "Return";
    if (k == "space") return "Space";
    if (k == "tab") return "Tab";
    if (k == "delete") return "Delete";
    if (k.size() == 1 && k[0] >= 'a' && k[0] <= 'z')
        return std::string(1, static_cast<char>(k[0] - 'a' + 'A'));
    if (k.find('+') == std::string_view::npos) return std::string(k);
    // A modified chord keeps the spelling the menu uses, made readable:
    // "cmd+shift+f" reads as the chord a reader would say out loud.
    std::string out;
    std::size_t from = 0;
    while (from <= k.size()) {
        const std::size_t at = k.find('+', from);
        const std::string_view part =
            k.substr(from, at == std::string_view::npos ? k.size() - from : at - from);
        if (!out.empty()) out += " ";
        if (part == "cmd") out += "Cmd";
        else if (part == "ctrl") out += "Ctrl";
        else if (part == "opt") out += "Opt";
        else if (part == "shift") out += "Shift";
        else out += display_token(part);
        if (at == std::string_view::npos) break;
        from = at + 1;
    }
    return out;
}

inline std::string display(const Binding& b) {
    if (b.empty()) return "Unassigned";
    return b.chorded() ? display_token(b.first) + " then " + display_token(b.second)
                       : display_token(b.first);
}

// A chord something else already answers, in this file's spelling.
struct Held {
    std::string chord;
    std::string label;
};

struct Validation {
    bool ok = false;
    std::string explanation;
};

// What the recorder refuses, with the sentence the row shows. A held menu
// chord wins over triage whatever triage says, so binding one would draw a
// row that never fires; a plain key can't also open a sequence, because the
// sequence claims the next key and the plain command would never be reached.
template <typename BindingOf>
Validation validate(Command command, const Binding& candidate, BindingOf binding_of,
                    const std::vector<Held>& held) {
    if (candidate.empty() || candidate.first == "escape" || candidate.second == "escape")
        return {false, "Press a key, or two keys for a sequence. Escape cancels."};
    for (const Held& h : held)
        if (!h.chord.empty() && h.chord == candidate.first)
            return {false, "That chord belongs to " + h.label +
                                ", and a menu chord always answers first."};
    for (const Definition& d : kDefinitions) {
        if (d.command == command) continue;
        const Binding other = binding_of(d.command);
        if (other.empty()) continue;
        if (other == candidate)
            return {false, "Already used by " + std::string(d.label) + "."};
        if (other.first == candidate.first && other.chorded() != candidate.chorded())
            return {false, std::string(d.label) +
                                (other.chorded()
                                     ? " opens a sequence with that key, so it can't "
                                       "also stand alone."
                                     : " holds that key on its own, so it can't open "
                                       "a sequence.")};
    }
    return {true, ""};
}

}  // namespace hanabi::triage
