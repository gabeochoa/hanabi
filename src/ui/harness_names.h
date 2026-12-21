#pragma once

// The harness a session runs on, as the wire spells it (the journal backend
// HarnessKind: native / claude_code / codex / aurora_code) and as the reference
// names it on screen (Vocabulary.swift HarnessKind.displayName). A token this
// build does not know is shown as itself rather than guessed at.

#include <string>
#include <string_view>

namespace hanabi::harness {

inline std::string display_name(std::string_view token) {
    if (token == "native") return "journal";
    if (token == "claude_code") return "Claude Code";
    if (token == "codex") return "Codex (tier)";
    if (token == "aurora_code") return "Aurora Code";
    if (token == "mobile") return "Mobile";
    if (token == "codex_rc") return "Codex (development)";
    if (token == "pi") return "Pi";
    if (token == "codex_container") return "Codex (container)";
    if (token == "ensemble") return "Ensemble";
    if (token == "aurora_code_tier") return "Aurora Code (tier)";
    if (token == "aurora_code_container") return "Aurora Code (container)";
    return std::string(token);
}

}  // namespace hanabi::harness
