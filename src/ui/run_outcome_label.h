#pragma once

#include <string>
#include <string_view>

namespace hanabi::run_outcome {

// The divider prints the server's own word, lower case and all. An
// interrupted run wasn't necessarily stopped by the reader -- an
// ancestor, a brake or the platform can end one -- so "Stopped by you"
// claimed an author the wire never named, beside a "completed" that
// kept its own spelling.
inline std::string label(std::string_view outcome) {
    if (outcome == "handed_off") return "Handed off";
    return std::string(outcome);
}

inline std::string label(std::string_view outcome, std::string_view note) {
    std::string out = label(outcome);
    if (!note.empty()) out += " \xc2\xb7 " + std::string(note);
    return out;
}

}
