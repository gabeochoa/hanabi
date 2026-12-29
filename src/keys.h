#pragma once

// ---------------------------------------------------------------------------
// Keyboard reads for app shortcuts.
//
// This used to hand-write an #ifdef choosing between the e2e injector and the
// graphics layer. afterhours::input already IS that branch (input_system.h),
// and platform_test_input.h says so in its own header -- "this replaces the
// need for per-project backend-specific wrappers". So these now forward, which
// means the shipping build and the scripted-test build run the SAME path
// instead of two that can drift.
//
// The key codes come from afterhours::keys for the same reason: they were a
// second copy of core/key_codes.h, and two copies of the same numbers drift.
//
// What remains here is only the app's vocabulary: which chords hanabi binds,
// named so a shortcut site reads as its chord rather than as a magic number.
// ---------------------------------------------------------------------------

#include <array>
#include <cstdio>
#include <cstdlib>
#include <optional>

#include <afterhours/src/core/key_codes.h>
#include <afterhours/src/plugins/input_system.h>

#include "capture_shortcut.h"
#include "shortcuts.h"

namespace hanabi::keys {

namespace ah = afterhours::keys;

inline constexpr int kLeftSuper = ah::LEFT_SUPER;
inline constexpr int kRightSuper = ah::RIGHT_SUPER;
inline constexpr int kEscape = ah::ESCAPE;
inline constexpr int kComma = ah::COMMA;
inline constexpr int kSlash = ah::SLASH;
// Cmd+\ splits the pane. The chord is what VS Code, Zed and Sublime all use
// for the same action, and it was the one obvious candidate this app had not
// already taken: Cmd + B , C , F , G , K , N , W , comma and slash are bound
// (shortcuts_system.h lists every one), and A / arrows / Backspace belong to
// text editing (input_mapping.h). Backslash was bound to nothing anywhere.
inline constexpr int kBackslash = ah::BACKSLASH;
inline constexpr int kB = ah::B;
inline constexpr int kC = ah::C;
inline constexpr int kF = ah::F;
inline constexpr int kG = ah::G;
inline constexpr int kK = ah::K;
inline constexpr int kN = ah::N;
inline constexpr int kP = ah::P;
inline constexpr int kV = ah::V;
inline constexpr int kX = ah::X;
inline constexpr int kZ = ah::Z;
inline constexpr int kW = ah::W;

// Tab: the one keystroke in this app whose whole purpose is to move focus, and
// so the one that brings the focus ring out (ui/focus_visible.h). The arrows
// are NOT here — they walk a caret or a list cursor, each of which draws its
// own indicator, and preload.cpp's arrows_tab = false keeps them off focus
// entirely.
inline constexpr int kTab = ah::TAB;

// Transcript navigation.
inline constexpr int kPageUp = ah::PAGE_UP;
inline constexpr int kPageDown = ah::PAGE_DOWN;
inline constexpr int kHome = ah::HOME;
inline constexpr int kEnd = ah::END;
inline constexpr int kUp = ah::UP;
inline constexpr int kDown = ah::DOWN;
inline constexpr int kLeft = ah::LEFT;
inline constexpr int kRight = ah::RIGHT;

// Text editing chords hanabi has to drive itself (text_edit_chords_system.h).
inline constexpr int kBackspace = ah::BACKSPACE;

// Opens the row a list's keyboard cursor is on.
inline constexpr int kEnter = ah::ENTER;

inline constexpr int kSpace = ah::SPACE;

inline bool pressed(int key) { return afterhours::input::is_key_pressed(key); }
inline bool down(int key) { return afterhours::input::is_key_down(key); }

// The Cmd modifier, either side.
inline bool cmd_down() { return down(kLeftSuper) || down(kRightSuper); }

// The Ctrl modifier, either side. Control has its own macOS meaning (the
// Cocoa emacs set in fields, Ctrl+Tab, Ctrl+P/N in lists); it is not a
// second Command. The harness holds real Super for CMD+ now, so no test
// needs the old alias (afterhours_gaps.md #49/#256 are fixed upstream).
inline bool ctrl_down() {
    return down(ah::LEFT_CONTROL) || down(ah::RIGHT_CONTROL);
}

// Either chord modifier, for sites that only ask "is this a chord".
inline bool cmd_or_ctrl_down() { return cmd_down() || ctrl_down(); }

// The Shift modifier, either side. Shift both turns a chord around (Cmd+Shift+G
// is Cmd+G backwards) and tells two chords on the same key apart (Cmd+F finds
// in this thread, Cmd+Shift+F searches all of them), so every chord site has to
// read it the same way it reads Cmd.
inline bool shift_down() {
    return down(ah::LEFT_SHIFT) || down(ah::RIGHT_SHIFT);
}

inline bool option_down() {
    return down(ah::LEFT_ALT) || down(ah::RIGHT_ALT);
}

inline std::uint8_t shortcut_modifiers() {
    // No Ctrl-as-Command alias in the e2e build any more: the harness holds
    // real Super for CMD+ (vendor key_codes.h parse_key_combo), and the
    // alias meant Ctrl+K opened the palette in tests while a Mac sends it
    // to the field. Control keeps its own meaning everywhere.
    std::uint8_t modifiers = 0;
    if (cmd_down()) modifiers |= hanabi::shortcuts::CommandModifier;
    if (shift_down()) modifiers |= hanabi::shortcuts::ShiftModifier;
    if (option_down()) modifiers |= hanabi::shortcuts::OptionModifier;
    if (ctrl_down()) modifiers |= hanabi::shortcuts::ControlModifier;
    return modifiers;
}

// Every modifier side that's down, in capture_shortcut.h's flags. The
// capture recorder reads a pair through this, so recording both Shifts
// and pressing them later are judged by the same bits.
inline unsigned long long modifier_side_flags() {
    namespace cs = hanabi::capture_shortcut;
    unsigned long long flags = 0;
    if (down(ah::LEFT_CONTROL)) flags |= cs::kLeftControl;
    if (down(ah::RIGHT_CONTROL)) flags |= cs::kRightControl;
    if (down(ah::LEFT_SHIFT)) flags |= cs::kLeftShift;
    if (down(ah::RIGHT_SHIFT)) flags |= cs::kRightShift;
    if (down(ah::LEFT_SUPER)) flags |= cs::kLeftCommand;
    if (down(ah::RIGHT_SUPER)) flags |= cs::kRightCommand;
    if (down(ah::LEFT_ALT)) flags |= cs::kLeftOption;
    if (down(ah::RIGHT_ALT)) flags |= cs::kRightOption;
    return flags;
}

inline bool shortcut_pressed(hanabi::shortcuts::Shortcut shortcut) {
    // Modifiers first: a plain E isn't Export's key to poll, and polling it
    // would make an off triage layer look as though it read the letter. A
    // chord carrying every modifier this one asks for still polls, so a
    // near miss like Cmd+Shift+- reads as a miss rather than as silence.
    const std::uint8_t held = shortcut_modifiers();
    if ((shortcut.modifiers & held) != shortcut.modifiers) return false;
    return pressed(shortcut.key) && shortcut.modifiers == held;
}

inline std::optional<hanabi::shortcuts::Shortcut> capture_shortcut() {
    using namespace afterhours::keys;
    static constexpr std::array<int, 62> supported{{
        A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W,
        X, Y, Z, ZERO, ONE, TWO, THREE, FOUR, FIVE, SIX, SEVEN, EIGHT, NINE,
        APOSTROPHE, COMMA, MINUS, PERIOD, SLASH, SEMICOLON, EQUAL, LEFT_BRACKET,
        BACKSLASH, RIGHT_BRACKET, GRAVE, SPACE, TAB, ENTER, BACKSPACE, DELETE_KEY,
        LEFT, RIGHT, UP, DOWN, HOME, END, PAGE_UP, PAGE_DOWN, F1, F2,
    }};
    for (const int key : supported)
        if (pressed(key))
            return hanabi::shortcuts::Shortcut{key, shortcut_modifiers()};
    for (int key = F3; key <= F12; ++key)
        if (pressed(key))
            return hanabi::shortcuts::Shortcut{key, shortcut_modifiers()};
    return std::nullopt;
}

// One key as triage spells it, or nothing. Return, digits and punctuation
// are keys here, not just letters: the shipped table binds Return and "/",
// and a recorder that couldn't read them couldn't put them back. A modified
// chord takes shortcuts.h's own spelling, so a collision with a menu chord
// is a string comparison. Escape never appears -- it cancels a recording and
// clears a cursor, and no command may take it.
inline std::string triage_token_pressed() {
    const auto candidate = capture_shortcut();
    if (!candidate) return {};
    if (candidate->modifiers != 0) return hanabi::shortcuts::serialize(*candidate);
    std::string name = hanabi::shortcuts::key_name(candidate->key);
    for (char& c : name)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (name == "forward delete") name = "forward-delete";
    if (name == "page up") name = "page-up";
    if (name == "page down") name = "page-down";
    return name == "unknown" ? std::string() : name;
}

}  // namespace hanabi::keys
