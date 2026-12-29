#pragma once

#include <string>
#include <string_view>

namespace hanabi::quit_confirmation {

enum class Invocation { QuitShortcut, Explicit };
enum class Answer { Quit, Cancel };

inline Invocation invocation(bool isKeyDown, bool commandDown, std::string_view charactersIgnoringModifiers) {
    if (!isKeyDown || !commandDown) return Invocation::Explicit;
    if (charactersIgnoringModifiers != "q" && charactersIgnoringModifiers != "Q") return Invocation::Explicit;
    return Invocation::QuitShortcut;
}

inline bool should_ask(bool enabled, Invocation inv) { return enabled && inv == Invocation::QuitShortcut; }

// What Cmd+Q alone does. Quit from a menu never asks, waits, or counts
// presses, whichever of these is chosen -- the modes guard the chord,
// because the chord is the one a hand can hit by accident. Ask is the
// sheet this app always had, and it stays the default.
enum class Mode { Ask, Direct, Hold, DoublePress };

inline Mode mode_from(std::string_view name, bool confirmQuit) {
    if (name == "direct") return Mode::Direct;
    if (name == "hold") return Mode::Hold;
    if (name == "double") return Mode::DoublePress;
    if (name == "ask") return Mode::Ask;
    // A settings file from before the modes: the old switch decides.
    return confirmQuit ? Mode::Ask : Mode::Direct;
}

inline std::string_view mode_name(Mode mode) {
    switch (mode) {
        case Mode::Direct: return "direct";
        case Mode::Hold: return "hold";
        case Mode::DoublePress: return "double";
        case Mode::Ask: return "ask";
    }
    return "ask";
}

inline constexpr double kHoldSeconds = 1.2;
inline constexpr double kDoublePressSeconds = 0.9;

// Whether this press completes a double press begun at `firstAt`.
// Pure, so the native monitor only has to know what time it is.
inline bool double_press_completes(double firstAt, double now) {
    return firstAt > 0.0 && now >= firstAt && now - firstAt <= kDoublePressSeconds;
}

inline bool should_disable(Answer answer, bool suppressionOn) { return answer == Answer::Quit && suppressionOn; }

inline constexpr int kButtonCount = 2;

inline Answer answer_for_button(int offset) {
    if (offset == 0) return Answer::Quit;
    return Answer::Cancel;
}

inline std::string title(std::string_view appName) { return "Quit " + std::string(appName) + "?"; }

inline std::string body(std::string_view appName) {
    return "Are you sure you want to quit " + std::string(appName) + "? All its windows will close.";
}

inline constexpr std::string_view kQuitButton = "Quit";
inline constexpr std::string_view kCancelButton = "Cancel";
inline constexpr std::string_view kSuppressionTitle = "Don't ask again";

}
