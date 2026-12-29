#pragma once

// What takes a screenshot: both Shift keys, any other modifier pair, or
// an ordinary chord.
//
// The capture shortcut used to be Ctrl+Shift+4 and nothing else, which
// put the one shortcut meant to work while another app is in front on a
// chord nobody could move off whatever that app did with it. A modifier
// pair is the better default for exactly that job -- no app binds both
// Shifts to anything, and the press doesn't type -- so someone who has
// never switched capture on gets Both Shifts, while someone who already
// had it on keeps the chord their hands know.
//
// Nothing here registers anything. A chord goes to Carbon the way it
// always did (native_extras.mm); a pair can't, because Carbon hotkeys
// have no left and right, so the native side watches flagsChanged and
// feeds the flags through PairTracker below. The rules stay here, where
// a test can hold them without a window server.
//
// Conflicts come from the keybinding registry, not the menu table. That
// distinction is the point: a chord held system-wide swallows the
// keystroke before focus gets a say, so a reader's rule that only means
// Cmd+W while a panel is open is still taken away by a global Cmd+W.
// The recorder names every command the chord can mean, clause included,
// instead of checking menus and calling the chord free.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "global_hotkeys.h"
#include "keybindings.h"

namespace hanabi::capture_shortcut {

struct Binding {
    // One shortcuts:: modifier bit when this is a pair, 0 when it's a
    // chord. A pair has no key and a chord always does, so the two
    // halves can't both be set by anything that builds one here.
    std::uint8_t pair = 0;
    shortcuts::Shortcut chord;
    constexpr bool is_pair() const { return pair != 0; }
    constexpr bool operator==(const Binding&) const = default;
};

inline constexpr Binding both_shifts() {
    return Binding{shortcuts::ShiftModifier, {}};
}

// The chord capture shipped with, for a settings file that already had
// capture switched on before there was a choice to record.
inline constexpr Binding legacy_chord() {
    return Binding{0, {afterhours::keys::FOUR,
                       static_cast<std::uint8_t>(shortcuts::ControlModifier |
                                                  shortcuts::ShiftModifier)}};
}

inline constexpr bool known_pair(std::uint8_t pair) {
    return pair == shortcuts::ShiftModifier ||
           pair == shortcuts::CommandModifier ||
           pair == shortcuts::OptionModifier ||
           pair == shortcuts::ControlModifier;
}

inline std::string serialize(Binding binding) {
    if (!binding.is_pair()) return shortcuts::serialize(binding.chord);
    switch (binding.pair) {
        case shortcuts::ShiftModifier: return "both-shift";
        case shortcuts::CommandModifier: return "both-command";
        case shortcuts::OptionModifier: return "both-option";
        case shortcuts::ControlModifier: return "both-control";
        default: return {};
    }
}

inline std::optional<Binding> parse(std::string_view encoded) {
    if (encoded == "both-shift") return both_shifts();
    if (encoded == "both-command") return Binding{shortcuts::CommandModifier, {}};
    if (encoded == "both-option") return Binding{shortcuts::OptionModifier, {}};
    if (encoded == "both-control") return Binding{shortcuts::ControlModifier, {}};
    if (const auto chord = shortcuts::parse(encoded))
        return Binding{0, *chord};
    return std::nullopt;
}

// "Shift Shift", so the recorder draws the two keycaps the reader
// actually presses. The sentence beside it says Both Shifts in words.
inline std::string display(Binding binding) {
    if (!binding.is_pair()) return shortcuts::display(binding.chord);
    const char* one = binding.pair == shortcuts::ShiftModifier     ? "Shift"
                      : binding.pair == shortcuts::CommandModifier ? "Cmd"
                      : binding.pair == shortcuts::OptionModifier  ? "Opt"
                                                                    : "Ctrl";
    return std::string(one) + " " + one;
}

inline std::string words(Binding binding) {
    if (!binding.is_pair()) return shortcuts::display(binding.chord);
    switch (binding.pair) {
        case shortcuts::ShiftModifier: return "Both Shift keys together";
        case shortcuts::CommandModifier: return "Both Command keys together";
        case shortcuts::OptionModifier: return "Both Option keys together";
        default: return "Both Control keys together";
    }
}

// A command title without its trailing ellipsis: "Command Palette…."
// isn't a sentence anyone wrote.
inline std::string plain_title(std::string title) {
    const std::string_view ellipsis = "\xe2\x80\xa6";
    if (title.size() >= ellipsis.size() &&
        title.compare(title.size() - ellipsis.size(), ellipsis.size(),
                      ellipsis) == 0)
        title.resize(title.size() - ellipsis.size());
    return title;
}

struct Validation {
    bool ok = false;
    std::string explanation;
};

// Whether capture may claim this, given everything else that already
// answers a chord: the registry (menus, the keyboard-only commands and
// the reader's rules, in that order) and the two focus-gated globals,
// switched on or not -- a disabled global that capture quietly took
// would refuse to switch back on later, somewhere the reader couldn't
// connect to this press.
inline Validation validate(Binding binding,
                           const keybindings::Registry& registry,
                           const globals::Requests& held) {
    if (binding.is_pair()) {
        if (!known_pair(binding.pair))
            return {false, "That isn't a modifier pair."};
        // No rule can name a pair and no Carbon chord is one, so a pair
        // is free by construction rather than by a check that passed.
        return {true, {}};
    }
    const shortcuts::Shortcut chord = binding.chord;
    if (chord.empty() || !globals::carbon_key(chord.key))
        return {false,
                "That key cannot be a global shortcut. Try a letter, a "
                "number, a function key, or both Shift keys."};
    if ((chord.modifiers & globals::kRequiredAny) == 0)
        return {false,
                "A capture chord needs Command, Control or Option, or "
                "it would take that key from every app."};
    // Reserved chords stay reserved. Only a Command chord can be one,
    // and shortcuts.h already lists them for every other recorder.
    if (chord.modifiers & shortcuts::CommandModifier) {
        if (const auto ok = shortcuts::validate_chord(chord); !ok.ok)
            return {false, ok.explanation};
    }
    const auto conflicts = registry.conflicts(chord);
    if (!conflicts.empty()) {
        std::string out = shortcuts::display(chord) + " is already ";
        for (std::size_t i = 0; i < conflicts.size(); ++i) {
            if (i > 0) out += i + 1 == conflicts.size() ? ", and " : ", ";
            out += plain_title(conflicts[i].command->title);
            if (!conflicts[i].when.empty())
                out += " when " + conflicts[i].when;
        }
        out += ". Press another shortcut, or both Shift keys.";
        return {false, out};
    }
    for (const auto& item : globals::kDefinitions)
        if (shortcuts::canonical(held[globals::index(item.slot)].shortcut) ==
            shortcuts::canonical(chord))
            return {false, shortcuts::display(chord) + " is already " +
                               std::string(item.title) +
                               ". Press another shortcut, or both Shift keys."};
    return {true, {}};
}

// ---- The pair, as flags ------------------------------------------------------
//
// AppKit separates left from right only in the low, device-dependent
// bits of modifierFlags; the named flags above them say Shift is down
// and not which one. These are those bits (NX_DEVICELSHIFTKEYMASK and
// friends), spelled here so the tracker doesn't need AppKit to be
// tested and the native side doesn't need a second copy.
inline constexpr unsigned long long kLeftControl = 0x0001;
inline constexpr unsigned long long kLeftShift = 0x0002;
inline constexpr unsigned long long kRightShift = 0x0004;
inline constexpr unsigned long long kLeftCommand = 0x0008;
inline constexpr unsigned long long kRightCommand = 0x0010;
inline constexpr unsigned long long kLeftOption = 0x0020;
inline constexpr unsigned long long kRightOption = 0x0040;
inline constexpr unsigned long long kRightControl = 0x2000;
inline constexpr unsigned long long kEverySide =
    kLeftControl | kLeftShift | kRightShift | kLeftCommand |
    kRightCommand | kLeftOption | kRightOption | kRightControl;

inline constexpr unsigned long long pair_flags(std::uint8_t pair) {
    switch (pair) {
        case shortcuts::ShiftModifier: return kLeftShift | kRightShift;
        case shortcuts::CommandModifier: return kLeftCommand | kRightCommand;
        case shortcuts::OptionModifier: return kLeftOption | kRightOption;
        case shortcuts::ControlModifier: return kLeftControl | kRightControl;
        default: return 0;
    }
}

// The pair and nothing else. Caps Lock and Fn aren't in kEverySide, so
// neither spoils a press; a third modifier does, because Cmd with both
// Shifts is somebody reaching for a chord, not asking for a picture.
inline constexpr bool pair_down(Binding binding, unsigned long long flags) {
    return binding.is_pair() && (flags & kEverySide) == pair_flags(binding.pair);
}

// The pair a set of flags names, for the recorder.
inline std::optional<Binding> binding_from_flags(unsigned long long flags) {
    for (const std::uint8_t pair :
         {shortcuts::ShiftModifier, shortcuts::CommandModifier,
          shortcuts::OptionModifier, shortcuts::ControlModifier})
        if (pair_down(Binding{pair, {}}, flags)) return Binding{pair, {}};
    return std::nullopt;
}

// One press, however long the keys stay down. flagsChanged arrives for
// every modifier move, so holding both Shifts and tapping Command
// would otherwise be a second capture; the tracker re-arms only once
// the pair itself breaks.
struct PairTracker {
    bool complete = false;
    bool feed(Binding binding, unsigned long long flags) {
        if (!pair_down(binding, flags)) {
            // A third modifier over a held pair isn't the pair letting
            // go. Re-arming there means releasing Command photographs
            // the screen again, which nobody pressed anything for.
            if ((flags & pair_flags(binding.pair)) != pair_flags(binding.pair))
                complete = false;
            return false;
        }
        if (complete) return false;
        complete = true;
        return true;
    }
    void reset() { complete = false; }
};

}  // namespace hanabi::capture_shortcut
